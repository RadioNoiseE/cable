#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <errno.h>
#include <inttypes.h>
#include <openssl/evp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define API "https://api-launcher-jp.yo-star.com/api/launcher"
#define DOMAIN ".yo-star.com"
#define GAME_TAG "Arknights_JP"
#define VERSION "1.8.1" /* version of the official launcher */
#define SALT "DE7108E9B2842FD460F4777702727869"
#define PARALLEL 6
#define TRIES 5
#define MAX_JSON (64u << 20)

static void die(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fputs("akdl: ", stderr);
  vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  va_end(ap);
  exit(1);
}

static char *fmt(const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  int n = vsnprintf(NULL, 0, f, ap);
  va_end(ap);
  char *s = n < 0 ? NULL : malloc((size_t)n + 1);
  if (!s)
    die("out of memory");
  va_start(ap, f);
  vsnprintf(s, (size_t)n + 1, f, ap);
  va_end(ap);
  return s;
}

/* ---- CRC-64/XZ, slicing by 8 ---- */

static uint64_t crc_tab[8][256];

static void crc_init(void) {
  for (int i = 0; i < 256; i++) {
    uint64_t v = (uint64_t)i;
    for (int b = 0; b < 8; b++)
      v = v & 1 ? (v >> 1) ^ UINT64_C(0xC96C5795D7870F42) : v >> 1;
    crc_tab[0][i] = v;
  }
  for (int s = 1; s < 8; s++)
    for (int i = 0; i < 256; i++)
      crc_tab[s][i] =
          crc_tab[0][crc_tab[s - 1][i] & 0xff] ^ (crc_tab[s - 1][i] >> 8);
}

static int crc_file(const char *path, uint64_t *out) {
  static unsigned char buf[1 << 20];
  FILE *fp = fopen(path, "rb");
  if (!fp)
    return -1;
  uint64_t c = UINT64_MAX;
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
    const unsigned char *p = buf;
    for (; n >= 8; n -= 8, p += 8) {
      uint64_t w = 0;
      for (int i = 7; i >= 0; i--)
        w = w << 8 | p[i];
      w ^= c;
      c = 0;
      for (int i = 0; i < 8; i++)
        c ^= crc_tab[7 - i][w >> (8 * i) & 0xff];
    }
    while (n--)
      c = crc_tab[0][(c ^ *p++) & 0xff] ^ (c >> 8);
  }
  int bad = ferror(fp);
  fclose(fp);
  *out = ~c;
  return bad ? -1 : 0;
}

/* ---- HTTP and JSON ---- */

static void common_opts(CURL *h, const char *url) {
  curl_easy_setopt(h, CURLOPT_URL, url);
  curl_easy_setopt(h, CURLOPT_USERAGENT, "akdl/1.0");
  curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "https");
  curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(h, CURLOPT_MAXREDIRS, 3L);
  curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
  curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 60L);
}

struct buf {
  char *p;
  size_t n;
};

static size_t to_buf(char *d, size_t sz, size_t nm, void *arg) {
  struct buf *b = arg;
  size_t n = sz * nm;
  if (n > MAX_JSON - b->n)
    return 0;
  char *p = realloc(b->p, b->n + n + 1);
  if (!p)
    return 0;
  memcpy(p + b->n, d, n);
  b->p = p;
  b->n += n;
  p[b->n] = 0;
  return n;
}

static char *auth_header(void) {
  char *head = fmt("{\"game_tag\":\"" GAME_TAG
                   "\",\"time\":%lld,\"version\":\"" VERSION "\"}",
                   (long long)time(NULL));
  char *msg = fmt("%s" SALT, head);
  unsigned char md[EVP_MAX_MD_SIZE];
  unsigned int len;
  char hex[33];
  if (!EVP_Digest(msg, strlen(msg), md, &len, EVP_md5(), NULL) || len != 16)
    die("MD5 is unavailable in this OpenSSL");
  for (int i = 0; i < 16; i++)
    sprintf(hex + 2 * i, "%02x", md[i]);
  char *h = fmt("Authorization: {\"head\":%s,\"sign\":\"%s\"}", head, hex);
  free(head);
  free(msg);
  return h;
}

static cJSON *get_json(const char *url, int sign) {
  char err[CURL_ERROR_SIZE] = "";
  struct buf b = {0};
  struct curl_slist *hs = NULL;
  CURL *h = curl_easy_init();
  if (!h)
    die("curl_easy_init failed");
  common_opts(h, url);
  curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(h, CURLOPT_ERRORBUFFER, err);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, to_buf);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &b);
  if (sign) {
    char *a = auth_header();
    hs = curl_slist_append(hs, a);
    hs = curl_slist_append(hs, "Content-Type: application/json;charset=UTF-8");
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hs);
    free(a);
  }
  CURLcode rc = curl_easy_perform(h);
  if (rc != CURLE_OK)
    die("%s: %s", url, *err ? err : curl_easy_strerror(rc));
  cJSON *j = cJSON_Parse(b.p ? b.p : "");
  if (!j)
    die("%s: response is not JSON", url);
  free(b.p);
  curl_slist_free_all(hs);
  curl_easy_cleanup(h);
  return j;
}

/* Signed call; returns the "data" object of the envelope. */
static cJSON *api(const char *path) {
  char *url = fmt(API "%s", path);
  cJSON *j = get_json(url, 1);
  cJSON *code = cJSON_GetObjectItemCaseSensitive(j, "code");
  cJSON *msg = cJSON_GetObjectItemCaseSensitive(j, "msg");
  cJSON *data = cJSON_GetObjectItemCaseSensitive(j, "data");
  if (!cJSON_IsNumber(code) || code->valueint != 200 || !cJSON_IsObject(data))
    die("%s: API error %d: %s", url, cJSON_IsNumber(code) ? code->valueint : -1,
        cJSON_IsString(msg) ? msg->valuestring : "unexpected response");
  free(url);
  return data; /* the envelope lives until exit */
}

static const char *str(const cJSON *o, const char *key) {
  cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
  if (!cJSON_IsString(v))
    die("field \"%s\" is missing from the response", key);
  return v->valuestring;
}

/* Only accept https://<something>.yo-star.com */
static void check_url(const char *url) {
  CURLU *u = curl_url();
  char *scheme = NULL, *host = NULL;
  size_t d = strlen(DOMAIN);
  if (!u || curl_url_set(u, CURLUPART_URL, url, 0) ||
      curl_url_get(u, CURLUPART_SCHEME, &scheme, 0) ||
      curl_url_get(u, CURLUPART_HOST, &host, 0) || strcmp(scheme, "https") ||
      strlen(host) <= d || strcasecmp(host + strlen(host) - d, DOMAIN))
    die("refusing unexpected URL: %s", url);
  curl_free(scheme);
  curl_free(host);
  curl_url_cleanup(u);
}

/* ---- paths ---- */

/* Strip one leading slash; refuse anything that could leave the directory. */
static const char *safe_path(const char *p) {
  if (*p == '/')
    p++;
  for (const char *s = p;;) {
    size_t n = strcspn(s, "/");
    if (n == 0 || (n == 1 && s[0] == '.') ||
        (n == 2 && s[0] == '.' && s[1] == '.'))
      die("unsafe path in manifest: %s", p);
    for (size_t i = 0; i < n; i++)
      if (s[i] == '\\' || (unsigned char)s[i] < 0x20)
        die("unsafe path in manifest");
    if (!s[n])
      return p;
    s += n + 1;
  }
}

static char *escape_path(const char *p) {
  char *out = fmt("%s", "");
  for (;;) {
    size_t n = strcspn(p, "/");
    char *e = curl_easy_escape(NULL, p, (int)n);
    char *next = fmt("%s/%s", out, e);
    curl_free(e);
    free(out);
    out = next;
    if (!p[n])
      return out; /* begins with '/' */
    p += n + 1;
  }
}

static void make_parents(const char *path) {
  char *s = fmt("%s", path);
  for (char *p = s + 1; *p; p++)
    if (*p == '/') {
      *p = 0;
      if (mkdir(s, 0755) && errno != EEXIST)
        die("mkdir %s: %s", s, strerror(errno));
      *p = '/';
    }
  free(s);
}

static int64_t size_of(const char *path) {
  struct stat st;
  return stat(path, &st) || !S_ISREG(st.st_mode) ? -1 : (int64_t)st.st_size;
}

/* ---- downloads ---- */

enum state { PENDING, ACTIVE, DONE };

struct file {
  const char *rel;
  char *path, *part;
  uint64_t crc;
  int64_t size, have;
  enum state state;
  int tries, started;
  time_t not_before;
  FILE *fp;
  CURL *h;
  char err[CURL_ERROR_SIZE];
};

static size_t to_file(char *d, size_t sz, size_t nm, void *arg) {
  struct file *f = arg;
  size_t n = sz * nm;
  if (!f->started) {
    long status = 0;
    curl_easy_getinfo(f->h, CURLINFO_RESPONSE_CODE, &status);
    f->started = 1;
    if (status == 200 && f->have > 0) { /* server ignored our Range */
      if (fflush(f->fp) || ftruncate(fileno(f->fp), 0))
        return 0;
      f->have = 0;
    } else if (status != 200 && status != 206) {
      return 0;
    }
  }
  if ((int64_t)n > f->size - f->have)
    return 0;
  if (fwrite(d, 1, n, f->fp) != n)
    die("write %s: %s", f->part, strerror(errno));
  f->have += (int64_t)n;
  return n;
}

static void start(CURLM *m, struct file *f, const char *cdn[2],
                  const char *source) {
  f->have = size_of(f->part);
  if (f->have > f->size) {
    if (unlink(f->part))
      die("unlink %s: %s", f->part, strerror(errno));
    f->have = 0;
  }
  if (f->have < 0)
    f->have = 0;
  f->fp = fopen(f->part, "ab");
  if (!f->fp)
    die("open %s: %s", f->part, strerror(errno));
  f->started = 0;
  f->err[0] = 0;
  f->state = ACTIVE;

  const char *base = cdn[f->tries ? 1 : 0];
  size_t bl = strlen(base);
  while (bl && base[bl - 1] == '/')
    bl--;
  char *src = escape_path(source), *rel = escape_path(f->rel);
  char *url = fmt("%.*s%s%s", (int)bl, base, src, rel);
  f->h = curl_easy_init();
  if (!f->h)
    die("curl_easy_init failed");
  common_opts(f->h, url);
  curl_easy_setopt(f->h, CURLOPT_PRIVATE, f);
  curl_easy_setopt(f->h, CURLOPT_ERRORBUFFER, f->err);
  curl_easy_setopt(f->h, CURLOPT_WRITEFUNCTION, to_file);
  curl_easy_setopt(f->h, CURLOPT_WRITEDATA, f);
  if (f->have > 0) {
    char *r = fmt("%" PRId64 "-", f->have);
    curl_easy_setopt(f->h, CURLOPT_RANGE, r);
    free(r);
  }
  if (curl_multi_add_handle(m, f->h))
    die("curl_multi_add_handle failed");
  free(src);
  free(rel);
  free(url);
}

/* Check a complete .part file and move it into place. */
static int promote(struct file *f) {
  uint64_t crc;
  if (size_of(f->part) != f->size)
    return 0;
  if (crc_file(f->part, &crc))
    die("read %s: %s", f->part, strerror(errno));
  if (crc != f->crc) {
    unlink(f->part);
    snprintf(f->err, sizeof f->err, "checksum mismatch");
    return 0;
  }
  if (rename(f->part, f->path))
    die("rename %s: %s", f->part, strerror(errno));
  f->state = DONE;
  return 1;
}

static void finish(CURLM *m, struct file *f, CURLcode rc) {
  curl_multi_remove_handle(m, f->h);
  curl_easy_cleanup(f->h);
  f->h = NULL;
  if (fclose(f->fp))
    die("write %s: %s", f->part, strerror(errno));
  f->fp = NULL;
  if (rc == CURLE_OK && promote(f))
    return;
  if (!f->err[0])
    snprintf(f->err, sizeof f->err, "%s",
             rc ? curl_easy_strerror(rc) : "incomplete file");
  if (++f->tries >= TRIES)
    die("%s: %s (run again to resume)", f->rel, f->err);
  fprintf(stderr, "\nretry %d: %s: %s\n", f->tries, f->rel, f->err);
  f->state = PENDING;
  f->not_before = time(NULL) + 2 * f->tries;
}

int main(int argc, char **argv) {
  if (argc != 2 || argv[1][0] == '-') {
    fprintf(stderr, "usage: akdl DIRECTORY\n");
    return 2;
  }
  char *dir = fmt("%s", argv[1]);
  for (size_t n = strlen(dir); n > 1 && dir[n - 1] == '/';)
    dir[--n] = 0;
  if (!*dir)
    die("empty directory name");
  crc_init();
  if (curl_global_init(CURL_GLOBAL_DEFAULT))
    die("curl_global_init failed");

  cJSON *game = api("/game/config");
  cJSON *cdns = api("/advanced/game/download/cdn");
  const char *cdn[2] = {str(cdns, "primary_cdn"), str(cdns, "back_up_cdn")};
  check_url(cdn[0]);
  check_url(cdn[1]);

  char *v = curl_easy_escape(NULL, str(game, "game_latest_version"), 0);
  char *p = curl_easy_escape(NULL, str(game, "game_latest_file_path"), 0);
  char *q = fmt("/game/config/json?version=%s&file_path=%s", v, p);
  const char *murl = str(api(q), "url");
  check_url(murl);
  cJSON *man = get_json(murl, 0);
  const char *source = safe_path(str(man, "source"));
  cJSON *list = cJSON_GetObjectItemCaseSensitive(man, "file"), *it;
  int count = cJSON_GetArraySize(list), n = 0, left = 0;
  if (count <= 0)
    die("manifest lists no files");
  printf("version %s, %d files\n", str(game, "game_latest_version"), count);

  struct file *fs = calloc((size_t)count, sizeof *fs);
  if (!fs)
    die("out of memory");
  int64_t total = 0, todo = 0;
  cJSON_ArrayForEach(it, list) {
    struct file *f = &fs[n++];
    char *e1, *e2;
    const char *size = str(it, "size"), *hash = str(it, "hash");
    f->rel = safe_path(str(it, "path"));
    errno = 0;
    f->size = strtoll(size, &e1, 10);
    f->crc = strtoull(hash, &e2, 10);
    if (errno || !*size || *e1 || f->size < 0 || !*hash || *e2)
      die("unexpected size or hash for %s", f->rel);
    f->path = fmt("%s/%s", dir, f->rel);
    f->part = fmt("%s.part", f->path);
    uint64_t crc;
    if (size_of(f->path) == f->size && !crc_file(f->path, &crc) &&
        crc == f->crc) {
      f->state = DONE;
    } else {
      make_parents(f->path);
      todo += f->size;
      left++;
    }
    total += f->size;
    fprintf(stderr, "\rchecking %d/%d", n, count);
  }
  fprintf(stderr, "\n");
  printf("%.2f GB total, %.2f GB in %d files to fetch\n", total / 1e9,
         todo / 1e9, left);
  fflush(stdout);

  CURLM *m = curl_multi_init();
  if (!m)
    die("curl_multi_init failed");
  int active = 0;
  time_t shown = 0;
  while (left) {
    time_t now = time(NULL);
    int64_t have = 0;
    for (int i = 0; i < count; i++) {
      struct file *f = &fs[i];
      if (active < PARALLEL && f->state == PENDING && now >= f->not_before) {
        if (f->size == 0 && (f->fp = fopen(f->part, "wb")))
          fclose(f->fp);
        if (promote(f)) { /* empty, or fully fetched by an earlier run */
          left--;
        } else {
          start(m, f, cdn, source);
          active++;
        }
      }
      have += f->state == DONE ? f->size : f->have;
    }
    if (now != shown) {
      fprintf(stderr, "\r%.2f / %.2f GB, %d files left\033[K", have / 1e9,
              total / 1e9, left);
      shown = now;
    }
    int running, msgs;
    if (curl_multi_perform(m, &running))
      die("curl_multi_perform failed");
    for (CURLMsg *msg; (msg = curl_multi_info_read(m, &msgs));) {
      if (msg->msg != CURLMSG_DONE)
        continue;
      struct file *f;
      CURLcode rc = msg->data.result; /* msg dies with the handle */
      curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &f);
      finish(m, f, rc);
      active--;
      if (f->state == DONE)
        left--;
    }
    if (left)
      curl_multi_poll(m, NULL, 0, 500, NULL);
  }
  curl_multi_cleanup(m);

  printf("\nup to date: %s\nstart: %s", dir, str(game, "game_start_exe_name"));
  cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(
                             game, "game_start_params")) if (cJSON_IsString(it))
      printf(" %s", it->valuestring);
  putchar('\n');
  return 0;
}
