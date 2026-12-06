#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>


#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>

#include "osal_bbuf.h"




static char *fname_alloc (void)
{
  static const char template[] = "bbuf_XXXXXX";
  const char *tmpdir = getenv ("TMPDIR");
  char *ret = NULL;

  if (!tmpdir)
    tmpdir = "/tmp";

  size_t fname_len = (sizeof template) + strlen (tmpdir) + 1 + 1;
  if (!(ret = malloc (fname_len))) {
    return NULL;
  }

  strcpy (ret, tmpdir);
  if (ret[0] && ret[strlen (ret) - 1] != '/')
    strcat (ret, "/");
  strcat (ret, template);
  return ret;
}

static void lfree (void *ptr)
{
  void *p = *(void **)ptr;
  free (p);
  *(void **)ptr = NULL;
}

static size_t lwrite (int fd, const uint8_t *buf, size_t len)
{
  size_t written = 0;
  while (written < len) {
    errno = 0;
    size_t nbytes = (size_t)write (fd, &buf[written], len - written);
    if (nbytes == 0)
      break;
    if (nbytes == (size_t)-1) {
      if (errno == EINTR)
        continue;
      break;
    }
    written += nbytes;
  }
  return written;
}

#if 0
static size_t lread (int fd, uint8_t *buf, size_t len)
{
  size_t got = 0;
  while (got < len) {
    errno = 0;
    size_t nbytes = (size_t)read (fd, &buf[got], len - got);
    if (nbytes == 0)
      break;
    if (nbytes == (size_t)-1) {
      if (errno == EINTR)
        continue;
      break;
    }
    got += nbytes;
  }
  return got;
}
#endif




struct osal_bbuf_t {
  size_t threshold;

  enum osal_bbuf_err_t errcode;
  char errstr[128];

  uint8_t *data;
  size_t data_idx;

  char *fname;
  int fd;

  void *map_addr;
  size_t map_len;
  bool mapped;        // True while a pointer from osal_bbuf_mmap() is live.
};

static enum osal_bbuf_err_t set_err (osal_bbuf_t *bb,
                                     enum osal_bbuf_err_t code,
                                     const char *msg)
{
  bb->errcode = code;
  snprintf (bb->errstr, sizeof bb->errstr, "%s", msg);
  return code;
}

osal_bbuf_t *osal_bbuf_new (size_t threshold)
{
  osal_bbuf_t *ret = NULL;

  if (!(ret = calloc (1, sizeof *ret)) ||
      !(ret->data = malloc (threshold ? threshold : 1))) {
    if (ret)
      free (ret->data);
    free (ret);
    return NULL;
  }

  ret->threshold = threshold;
  ret->fd = -1;

  return ret;
}

void osal_bbuf_free (osal_bbuf_t **bb)
{
  if (!bb || !*bb)
    return;

  osal_bbuf_t *b = *bb;
  osal_bbuf_munmap (b);
  free (b->data);
  if (b->fd >= 0)
    close (b->fd);
  if (b->fname) {
    remove (b->fname);
  }
  free (b->fname);
  free (b);
  *bb = NULL;
}


enum osal_bbuf_err_t osal_bbuf_append (osal_bbuf_t *bb,
                                       const uint8_t *src, size_t src_len)
{
  if (!bb)
    return osal_bbuf_err_PARAM;

  if (!src_len)
    return osal_bbuf_err_NONE;

  if (!src)
    return set_err (bb, osal_bbuf_err_PARAM, "NULL src with non-zero src_len");

  if (bb->mapped) {
    return set_err (bb, osal_bbuf_err_STATE,
                    "Cannot append while mapped; call osal_bbuf_munmap()");
  }

  if (src_len > SIZE_MAX - bb->data_idx) {
    return osal_bbuf_err_OOM;
  }

  if ((bb->data_idx + src_len) <= bb->threshold) {
    memcpy (&bb->data[bb->data_idx], src, src_len);
    bb->data_idx += src_len;
    return 0;
  }

  // If we hadn't opened the file yet, open it, move the buffer into the file.
  if (!bb->fname || bb->fd < 0) {
    if (!(bb->fname = fname_alloc ())) {
      bb->errcode = osal_bbuf_err_OOM;
      snprintf (bb->errstr, sizeof bb->errstr, "OOM allocating filename");
      return bb->errcode;
    }

    bb->fd = mkstemp (bb->fname);
    if (bb->fd < 0) {
      lfree (&bb->fname);
      bb->errcode = osal_bbuf_err_FILE_OPEN;
      snprintf (bb->errstr, sizeof bb->errstr, "Create tmpfile: %m");
      return bb->errcode;
    }
    // First move the existing buffer into the file
    size_t nbytes = lwrite (bb->fd, bb->data, bb->data_idx);
    if (nbytes != bb->data_idx) {
      bb->errcode = osal_bbuf_err_FILE_WRITE;
      snprintf (bb->errstr, sizeof bb->errstr, "%s: Failed to write: %m",
                bb->fname);
      close (bb->fd); bb->fd = -1;
      remove (bb->fname);
      lfree (&bb->fname);
      return bb->errcode;
    }
  }

  // Write the new data into the file
  off_t curpos = lseek (bb->fd, 0, SEEK_CUR);
  size_t nbytes = lwrite (bb->fd, src, src_len);
  if (nbytes != src_len) {
    bb->errcode = osal_bbuf_err_FILE_WRITE;
    snprintf (bb->errstr, sizeof bb->errstr, "%s: Failed to write: %m",
        bb->fname);
    lseek (bb->fd, curpos, SEEK_SET); // Same as above
    return bb->errcode;
  }
  free (bb->data);
  bb->data = NULL;
  bb->data_idx = bb->threshold;
  return 0;
}


enum osal_bbuf_err_t osal_bbuf_mmap (osal_bbuf_t *bb,
                                     uint8_t **dst, size_t *dst_len)
{
  if (!bb)
    return osal_bbuf_err_PARAM;

  if (!dst || !dst_len)
    return set_err (bb, osal_bbuf_err_PARAM, "NULL dst or dst_len");

  if (bb->map_addr && bb->map_len) {
    *dst = bb->map_addr;
    *dst_len = bb->map_len;
    return 0;
  }

  if (!bb->fname && !bb->data_idx) {
    *dst = NULL;
    *dst_len = 0;
    return 0;
  }

  *dst_len = 0;
  *dst = NULL;

  if (bb->fname && (bb->data_idx >= bb->threshold)) {
    struct stat sb; // sb.st_size;
    if ((fstat (bb->fd, &sb)) != 0) {
      bb->errcode = osal_bbuf_err_FILE_READ;
      snprintf (bb->errstr, sizeof bb->errstr, "%s: stat failure: %m", bb->fname);
      return bb->errcode;
    }
    bb->map_len = (size_t)sb.st_size;
    errno = 0;
    bb->map_addr = mmap (NULL, bb->map_len,
                         PROT_READ | PROT_WRITE,
                         MAP_PRIVATE,
                         bb->fd,
                         0);
    if (bb->map_addr == (void *)-1 || errno) {
      bb->map_addr = NULL;
      bb->map_len = 0;
      bb->errcode = osal_bbuf_err_FILE_MAP;
      snprintf (bb->errstr, sizeof bb->errstr, "%s: mmap failure: %m", bb->fname);
      return bb->errcode;
    }
    bb->mapped = true;
    *dst = bb->map_addr;
    *dst_len = bb->map_len;
    return 0;
  }

  if (bb->data && bb->data_idx) {
    bb->mapped = true;
    *dst = bb->data;
    *dst_len = bb->data_idx;
    return 0;
  }

  bb->errcode = osal_bbuf_err_UNKNOWN;
  snprintf (bb->errstr, sizeof bb->errstr, "Possibly corrupt bbuf_t object");
  return bb->errcode;

}

void osal_bbuf_munmap (osal_bbuf_t *bb)
{
  if (!bb)
    return;

  if (bb->map_addr)
    munmap (bb->map_addr, bb->map_len);
  bb->map_addr = NULL;
  bb->map_len = 0;
  bb->mapped = false;
}

const char *osal_bbuf_errstr (const osal_bbuf_t *bb)
{
  return bb ? bb->errstr : "NULL bbuf_t object";
}


enum osal_bbuf_err_t osal_bbuf_errcode (const osal_bbuf_t *bb)
{
  return bb ? bb->errcode : osal_bbuf_err_PARAM;
}





