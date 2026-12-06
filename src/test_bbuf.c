#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <inttypes.h>


#include <unistd.h>
#include <dirent.h>


#include "osal_bbuf.h"

#define ASSERT(condition,...) do { \
  if (!(condition)) { \
    fprintf (stderr, "%s:%i [%s()]: (%s) ", \
             __FILE__, __LINE__, __func__, #condition); \
    fprintf (stderr, __VA_ARGS__); \
    fflush (stderr); \
    nfails++; \
    goto cleanup; \
  } \
} while (0)

/* Return value of the most recent append/mmap call. The two wrappers below
 * record it so a failing test can report what the library actually returned,
 * independent of whether the library also recorded it in the bbuf. The macros
 * share the function names; the preprocessor does not expand a macro inside
 * its own expansion, so the inner call is the real function. */
static enum osal_bbuf_err_t last_rc = osal_bbuf_err_NONE;

#define osal_bbuf_append(...) (last_rc = osal_bbuf_append (__VA_ARGS__))
#define osal_bbuf_mmap(...)   (last_rc = osal_bbuf_mmap (__VA_ARGS__))

static const char *errname (enum osal_bbuf_err_t e)
{
  switch (e) {
  case osal_bbuf_err_NONE:        return "NONE";
  case osal_bbuf_err_PARAM:       return "PARAM";
  case osal_bbuf_err_OOM:         return "OOM";
  case osal_bbuf_err_FILE_OPEN:   return "FILE_OPEN";
  case osal_bbuf_err_FILE_READ:   return "FILE_READ";
  case osal_bbuf_err_FILE_WRITE:  return "FILE_WRITE";
  case osal_bbuf_err_FILE_MAP:    return "FILE_MAP";
  case osal_bbuf_err_STATE:       return "STATE";
  case osal_bbuf_err_UNKNOWN:     return "UNKNOWN";
  }
  return "?";
}

/* Call at the top of every cleanup: block that has a bbuf in scope. For a
 * failing test it prints what the last append/mmap returned and what the
 * library recorded (osal_bbuf_errcode / osal_bbuf_errstr). The two are shown
 * side by side because a mismatch (a call that failed while errcode() is still
 * NONE) is itself a library bug. A return value of NONE is printed too, so a
 * call that wrongly succeeded is visible. Passing tests stay quiet, since
 * several of them deliberately provoke PARAM and STATE errors. */
#define REPORT_ERR(bb) do { \
  if (nfails) { \
    enum osal_bbuf_err_t rec_ = (bb) ? osal_bbuf_errcode (bb) \
                                     : osal_bbuf_err_NONE; \
    { \
      const char *str_ = (bb) ? osal_bbuf_errstr (bb) : NULL; \
      fprintf (stderr, \
               "%s: last call returned %i (%s); osal_bbuf_errcode() = %i " \
               "(%s); osal_bbuf_errstr() = \"%s\"\n", \
               __func__, (int)last_rc, errname (last_rc), (int)rec_, \
               errname (rec_), str_ ? str_ : "(null)"); \
      if (last_rc != osal_bbuf_err_NONE && rec_ != last_rc) { \
        fprintf (stderr, \
                 "%s: library did not record the returned error in the " \
                 "bbuf\n", __func__); \
      } \
      fflush (stderr); \
    } \
  } \
} while (0)


/* Every test returns (nfails << 32) | npasses.
 *
 * Contract assumed by these tests (see osal_bbuf.h):
 *  - Any NULL parameter that makes no sense yields osal_bbuf_err_PARAM.
 *  - osal_bbuf_mmap() on an empty buffer returns NONE with *dst == NULL and
 *    *dst_len == 0.
 *  - The mapping stays valid until osal_bbuf_munmap() or osal_bbuf_free().
 *    The caller never frees or modifies it.
 *  - osal_bbuf_munmap() is a safe no-op for a NULL bb, when no mapping is
 *    active, and when called repeatedly.
 *  - osal_bbuf_append() while a mapping is active fails with
 *    osal_bbuf_err_STATE and leaves the buffer unchanged. After
 *    osal_bbuf_munmap() appending is legal again.
 *  - osal_bbuf_free() releases everything, including an active mapping.
 *
 * Tests never touch a mapped address after osal_bbuf_free(). The addresses
 * returned by osal_bbuf_mmap() are never compared; they are not guaranteed.
 */


static uint64_t hash (uint64_t h, uint8_t b)
{
  return h ^ ((h << 8) | b);
}

// Fill buf with a deterministic byte pattern indexed by base. Uses modulo
// 0x100 so every possible byte value is exercised.
static void fill_pattern (uint8_t *buf, size_t len, size_t base)
{
  for (size_t i=0; i<len; i++) {
    buf[i] = (uint8_t)((base + i) % 0x100);
  }
}


// Count regular directory entries (skipping "." and "..") in dir.
// Returns -1 on error.
static int dir_count_files (const char *dir)
{
  DIR *d = opendir (dir);
  if (!d) {
    return -1;
  }
  int n = 0;
  struct dirent *ent;
  while ((ent = readdir (d))) {
    if ((strcmp (ent->d_name, ".") == 0) ||
        (strcmp (ent->d_name, "..") == 0)) {
      continue;
    }
    n++;
  }
  closedir (d);
  return n;
}


// Point TMPDIR at a fresh private directory. tmpdir must be a writable
// buffer initialised to "/tmp/bbuf_test_XXXXXX". *saved receives a strdup()ed
// copy of the previous TMPDIR (or NULL if it was unset). Returns 0 on success.
static int tmpdir_enter (char *tmpdir, char **saved)
{
  const char *env = getenv ("TMPDIR");
  *saved = env ? strdup (env) : NULL;

  if (!mkdtemp (tmpdir)) {
    fprintf (stderr, "mkdtemp failed: %s\n", strerror (errno));
    return -1;
  }
  if (setenv ("TMPDIR", tmpdir, 1) != 0) {
    fprintf (stderr, "setenv failed: %s\n", strerror (errno));
    return -1;
  }
  return 0;
}

// Undo tmpdir_enter(): remove the directory and restore TMPDIR.
static void tmpdir_leave (const char *tmpdir, char *saved)
{
  rmdir (tmpdir);
  if (saved) {
    setenv ("TMPDIR", saved, 1);
    free (saved);
  } else {
    unsetenv ("TMPDIR");
  }
}


// Append src in a single call to a bbuf with the given threshold, map it,
// and verify length and content. Used by the threshold tests.
static uint64_t check_single_append_roundtrip (size_t threshold,
                                               const uint8_t *src, size_t len)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t *dst = NULL;
  size_t dstlen = 0;

  bb = osal_bbuf_new (threshold);
  ASSERT (bb != NULL, "Failed to create bbuf with threshold %zu\n", threshold);

  ASSERT (osal_bbuf_append (bb, src, len) == osal_bbuf_err_NONE,
          "append failed\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
          "mmap failed\n");

  ASSERT (dstlen == len, "Expected dstlen %zu, got %zu\n", len, dstlen);
  ASSERT (dst != NULL, "mmap returned NULL dst for non-empty buffer\n");
  ASSERT (memcmp (dst, src, len) == 0, "Content mismatch\n");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * Happy path (hash-based, spills to disk).
 * ------------------------------------------------------------------ */

static uint64_t test_happy_path (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;

#define BUFSIZE   (1024)
  static uint8_t buf[20] = {};
  static uint8_t check[20 * BUFSIZE] = {};
  uint8_t *dst = NULL;
  size_t dstlen = 0;
  uint64_t h = 0;

  bb = osal_bbuf_new (1025);
  ASSERT (bb != NULL, "Failed to create new bbuf_t object\n");

  size_t idx = 0;
  for (size_t i=0; i < BUFSIZE; i++) {
    for (size_t j=0; j < sizeof buf; j++) {
      buf[j] = (uint8_t)((idx) % 0x100);
      check[idx++] = buf[j];
      h = hash (h, buf[j]);
    }
    ASSERT (osal_bbuf_append (bb, buf, sizeof buf) == osal_bbuf_err_NONE,
            "Failed to append buf %zu\n", i);
  }

  ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
          "Failed to mmap the buffer\n");

  ASSERT ((sizeof check == dstlen), "Expected len %zu, got %zu\n",
          sizeof check, dstlen);

  uint64_t cs = 0;
  for (size_t i=0; i < dstlen; i++) {
    cs = hash (cs, dst[i]);
  }
  ASSERT (cs == h, "Hash failure: Expected %" PRIu64 ", got %" PRIu64 "\n",
          h, cs);

  for (size_t i=0; i<sizeof check; i++) {
    ASSERT (check[i] == dst[i], "Position %zu bytes differ: 0x%02x != 0x%02x\n",
            i, check[i], dst[i]);
  }

  ASSERT (((memcmp (check, dst, dstlen)) == 0), "Memory compare failure");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * NULL bb must be rejected with PARAM by every API that takes one and
 * can report an error. munmap returns void, so it must simply not crash.
 * ------------------------------------------------------------------ */

static uint64_t test_param_null_bb (void)
{
  uint64_t nfails = 0, npasses = 0;
  uint8_t data[8] = { 0 };
  uint8_t *dst = NULL;
  size_t dstlen = 0;

  ASSERT (osal_bbuf_append (NULL, data, sizeof data) == osal_bbuf_err_PARAM,
          "append(NULL, data, len) did not return PARAM\n");

  ASSERT (osal_bbuf_mmap (NULL, &dst, &dstlen) == osal_bbuf_err_PARAM,
          "mmap(NULL, &dst, &len) did not return PARAM\n");

  // Must not crash.
  osal_bbuf_munmap (NULL);

  npasses++;

cleanup:
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * NULL src with src_len > 0 must be rejected with PARAM. A zero-length
 * append is a no-op, so src is irrelevant there and must not be
 * dereferenced.
 * ------------------------------------------------------------------ */

static uint64_t test_param_null_src (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;

  bb = osal_bbuf_new (64);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, NULL, 10) == osal_bbuf_err_PARAM,
          "append(bb, NULL, 10) did not return PARAM\n");

  ASSERT (osal_bbuf_append (bb, (void *)0xff, 0) == osal_bbuf_err_NONE,
          "append(bb, 0xff, 0) did not return NONE\n");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * mmap requires every parameter to be non-NULL. A rejected call must not
 * poison the buffer: a valid mmap afterwards still has to work.
 * ------------------------------------------------------------------ */

static uint64_t test_param_null_mmap_args (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t src[32];
  uint8_t *dst = NULL;
  size_t dstlen = 0;

  fill_pattern (src, sizeof src, 0);

  bb = osal_bbuf_new (16);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, src, sizeof src) == osal_bbuf_err_NONE,
          "append failed\n");

  ASSERT (osal_bbuf_mmap (bb, NULL, &dstlen) == osal_bbuf_err_PARAM,
          "mmap(bb, NULL, &len) did not return PARAM\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, NULL) == osal_bbuf_err_PARAM,
          "mmap(bb, &dst, NULL) did not return PARAM\n");

  ASSERT (osal_bbuf_mmap (bb, NULL, NULL) == osal_bbuf_err_PARAM,
          "mmap(bb, NULL, NULL) did not return PARAM\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
          "valid mmap after rejected calls failed\n");

  ASSERT (dstlen == sizeof src, "Expected dstlen %zu, got %zu\n",
          sizeof src, dstlen);

  ASSERT (memcmp (dst, src, dstlen) == 0, "Content mismatch\n");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * Append of length 0 must be a no-op returning NONE; a subsequent mmap
 * must yield NONE with dst == NULL and dstlen == 0.
 * ------------------------------------------------------------------ */

static uint64_t test_append_zero_len (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t data[4] = { 0xde, 0xad, 0xbe, 0xef };
  uint8_t sentinel = 0;
  uint8_t *dst = &sentinel;   // non-NULL, so we can see it being cleared
  size_t dstlen = (size_t)-1;

  bb = osal_bbuf_new (128);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, data, 0) == osal_bbuf_err_NONE,
          "append of 0 bytes did not return NONE\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
          "mmap after zero-length append failed\n");

  ASSERT (dst == NULL, "Expected dst == NULL, got %p\n", (void *)dst);
  ASSERT (dstlen == 0, "Expected dstlen == 0, got %zu\n", dstlen);

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * mmap on a freshly-created bbuf (no appends) returns NONE, with
 * dst == NULL and dstlen == 0. Runs for both an in-memory-only and a
 * zero threshold bbuf.
 * ------------------------------------------------------------------ */

static uint64_t test_mmap_empty (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t sentinel = 0;
  uint8_t *dst = &sentinel;
  size_t dstlen = (size_t)-1;
  static const size_t thresholds[] = { 128, 0 };

  for (size_t i=0; i<sizeof thresholds / sizeof thresholds[0]; i++) {
    bb = osal_bbuf_new (thresholds[i]);
    ASSERT (bb != NULL, "Failed to create bbuf with threshold %zu\n",
            thresholds[i]);

    dst = &sentinel;
    dstlen = (size_t)-1;

    ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
            "mmap on empty bbuf (threshold %zu) did not return NONE\n",
            thresholds[i]);

    ASSERT (dst == NULL, "Expected dst == NULL on empty mmap, got %p\n",
            (void *)dst);

    ASSERT (dstlen == 0, "Expected dstlen == 0 on empty mmap, got %zu\n",
            dstlen);

    osal_bbuf_munmap (bb);
    osal_bbuf_free (&bb);
  }

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * Threshold exact: total == threshold. No spill expected; content must
 * round-trip byte-for-byte.
 * ------------------------------------------------------------------ */

static uint64_t test_threshold_exact (void)
{
  enum { THRESH = 256 };
  uint8_t src[THRESH];

  fill_pattern (src, sizeof src, 0);
  return check_single_append_roundtrip (THRESH, src, sizeof src);
}


/* ------------------------------------------------------------------
 * Threshold + 1: exactly one byte must spill to disk; total content
 * still has to round-trip.
 * ------------------------------------------------------------------ */

static uint64_t test_threshold_plus_one (void)
{
  enum { THRESH = 256 };
  uint8_t src[THRESH + 1];

  fill_pattern (src, sizeof src, 0);
  return check_single_append_roundtrip (THRESH, src, sizeof src);
}


/* ------------------------------------------------------------------
 * Threshold zero: every byte must go to disk.
 * ------------------------------------------------------------------ */

static uint64_t test_threshold_zero (void)
{
  uint8_t src[512];

  fill_pattern (src, sizeof src, 0);
  return check_single_append_roundtrip (0, src, sizeof src);
}


/* ------------------------------------------------------------------
 * A single append whose size itself crosses the threshold. This
 * exercises a different code path than many small appends.
 * ------------------------------------------------------------------ */

static uint64_t test_append_crosses_threshold (void)
{
  enum { THRESH = 64 };
  uint8_t src[THRESH * 4];

  fill_pattern (src, sizeof src, 0);
  return check_single_append_roundtrip (THRESH, src, sizeof src);
}


/* ------------------------------------------------------------------
 * A second mmap without an intervening munmap must succeed and yield
 * the same length and content. Whether the address is the same is not
 * specified, so each result is checked immediately after its own call
 * and the first pointer is not used afterwards.
 * ------------------------------------------------------------------ */

static uint64_t test_multiple_mmap (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t src[1024];
  uint8_t *dst = NULL;
  size_t len = 0;

  fill_pattern (src, sizeof src, 0);

  bb = osal_bbuf_new (64);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, src, sizeof src) == osal_bbuf_err_NONE,
          "append failed\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, &len) == osal_bbuf_err_NONE,
          "first mmap failed\n");
  ASSERT (len == sizeof src, "First mmap: expected len %zu, got %zu\n",
          sizeof src, len);
  ASSERT (memcmp (dst, src, len) == 0, "First mmap: content mismatch\n");

  dst = NULL;
  len = 0;

  ASSERT (osal_bbuf_mmap (bb, &dst, &len) == osal_bbuf_err_NONE,
          "second mmap failed\n");
  ASSERT (len == sizeof src, "Second mmap: expected len %zu, got %zu\n",
          sizeof src, len);
  ASSERT (memcmp (dst, src, len) == 0, "Second mmap: content mismatch\n");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * munmap followed by mmap must work and yield the same content.
 * ------------------------------------------------------------------ */

static uint64_t test_mmap_after_munmap (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t src[512];
  uint8_t *dst = NULL;
  size_t len = 0;

  fill_pattern (src, sizeof src, 7);

  bb = osal_bbuf_new (64);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, src, sizeof src) == osal_bbuf_err_NONE,
          "append failed\n");

  for (int round=0; round<3; round++) {
    dst = NULL;
    len = 0;

    ASSERT (osal_bbuf_mmap (bb, &dst, &len) == osal_bbuf_err_NONE,
            "mmap failed in round %i\n", round);
    ASSERT (len == sizeof src, "Round %i: expected len %zu, got %zu\n",
            round, sizeof src, len);
    ASSERT (memcmp (dst, src, len) == 0, "Round %i: content mismatch\n",
            round);

    osal_bbuf_munmap (bb);
  }

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * munmap must be safe: on a bbuf that was never mapped, repeatedly, and
 * on NULL. The bbuf must remain usable afterwards.
 * ------------------------------------------------------------------ */

static uint64_t test_munmap_safe (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  uint8_t src[128];
  uint8_t *dst = NULL;
  size_t len = 0;

  fill_pattern (src, sizeof src, 0);

  bb = osal_bbuf_new (32);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  // No mapping yet.
  osal_bbuf_munmap (bb);

  ASSERT (osal_bbuf_append (bb, src, sizeof src) == osal_bbuf_err_NONE,
          "append after no-op munmap failed\n");

  // No mapping yet, data present.
  osal_bbuf_munmap (bb);

  ASSERT (osal_bbuf_mmap (bb, &dst, &len) == osal_bbuf_err_NONE,
          "mmap failed\n");
  ASSERT (len == sizeof src, "Expected len %zu, got %zu\n", sizeof src, len);
  ASSERT (memcmp (dst, src, len) == 0, "Content mismatch\n");

  // Repeated munmap.
  osal_bbuf_munmap (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_munmap (bb);

  // NULL.
  osal_bbuf_munmap (NULL);

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * Appending while a mapping is active must fail with STATE and leave the
 * buffer unchanged. After munmap, appending is legal again and a later mmap
 * must see all of the data. Run for a buffer that has spilled to disk, for
 * one that is still entirely in memory, and for one where the rejected
 * append would itself have crossed the threshold; that last append would
 * free the in-memory block the caller's mapping points into.
 * ------------------------------------------------------------------ */

static uint64_t check_append_after_mmap (size_t threshold,
                                         size_t first_len, size_t second_len)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  static uint8_t first[4096];
  static uint8_t second[4096];
  static uint8_t expected[8192];
  uint8_t *dst = NULL;
  size_t len = 0;

  fill_pattern (first, first_len, 0);
  fill_pattern (second, second_len, first_len);
  memcpy (expected, first, first_len);
  memcpy (expected + first_len, second, second_len);

  bb = osal_bbuf_new (threshold);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, first, first_len) == osal_bbuf_err_NONE,
          "first append failed\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, &len) == osal_bbuf_err_NONE,
          "first mmap failed\n");
  ASSERT (len == first_len, "Expected len %zu, got %zu\n", first_len, len);

  // Append while mapped is an error.
  ASSERT (osal_bbuf_append (bb, second, second_len) == osal_bbuf_err_STATE,
          "append while mapped did not return STATE "
          "(threshold %zu, %zu + %zu bytes)\n",
          threshold, first_len, second_len);
  ASSERT (osal_bbuf_errcode (bb) == osal_bbuf_err_STATE,
          "errcode after rejected append is %i, expected STATE\n",
          osal_bbuf_errcode (bb));

  // The rejected append must not disturb the existing mapping.
  ASSERT (memcmp (dst, first, len) == 0,
          "Mapping changed after rejected append\n");

  osal_bbuf_munmap (bb);

  // Legal again.
  ASSERT (osal_bbuf_append (bb, second, second_len) == osal_bbuf_err_NONE,
          "append after munmap failed\n");

  dst = NULL;
  len = 0;
  ASSERT (osal_bbuf_mmap (bb, &dst, &len) == osal_bbuf_err_NONE,
          "second mmap failed\n");
  ASSERT (len == first_len + second_len, "Expected len %zu, got %zu\n",
          first_len + second_len, len);
  ASSERT (memcmp (dst, expected, len) == 0,
          "Content mismatch: rejected append leaked into the buffer, or the "
          "later append was lost\n");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}

// Already spilled to disk when mapped.
static uint64_t test_append_after_mmap_spilled (void)
{
  return check_append_after_mmap (64, 200, 300);
}

// Entirely in memory when mapped; the rejected append would also fit.
static uint64_t test_append_after_mmap_in_ram (void)
{
  return check_append_after_mmap (1024, 100, 100);
}

// In memory when mapped; the rejected append would cross the threshold.
static uint64_t test_append_after_mmap_spill (void)
{
  return check_append_after_mmap (1024, 100, 2000);
}


/* ------------------------------------------------------------------
 * free(NULL) and free(&null_ptr) must be safe no-ops. The double-pointer
 * signature strongly implies this is intended.
 * ------------------------------------------------------------------ */

static uint64_t test_free_null_safe (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *p = NULL;

  // Degenerate: pass NULL as the double-pointer itself. If the impl
  // dereferences it, the whole test binary crashes here, which is itself a
  // failure signal.
  osal_bbuf_free (NULL);

  // Pass a pointer to a NULL pointer; *p must remain NULL afterwards.
  osal_bbuf_free (&p);
  ASSERT (p == NULL, "Expected *p == NULL after free(&NULL), got %p\n",
          (void *)p);

  // Double-free of the same (now-NULL) handle must also be safe.
  osal_bbuf_free (&p);

  npasses++;

cleanup:
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * free must set the caller's pointer to NULL.
 * ------------------------------------------------------------------ */

static uint64_t test_free_nulls_pointer (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;

  bb = osal_bbuf_new (16);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  osal_bbuf_free (&bb);
  ASSERT (bb == NULL, "Expected bb == NULL after free, got %p\n", (void *)bb);

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * The backing file in $TMPDIR must be removed by osal_bbuf_free. The
 * header promises "Upon destruction all resources associated with an
 * instance of a bbuf_t are released."
 * ------------------------------------------------------------------ */

static uint64_t test_tmpfile_cleaned (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  char tmpdir[] = "/tmp/bbuf_test_XXXXXX";
  char *saved_tmpdir = NULL;
  uint8_t src[1024];
  int n;

  fill_pattern (src, sizeof src, 0);

  ASSERT (tmpdir_enter (tmpdir, &saved_tmpdir) == 0,
          "Failed to set up TMPDIR\n");

  bb = osal_bbuf_new (64);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, src, sizeof src) == osal_bbuf_err_NONE,
          "append failed\n");

  // After spilling, a backing file must exist in tmpdir.
  n = dir_count_files (tmpdir);
  ASSERT (n > 0,
          "Expected backing file in %s, found %i "
          "(implementation may not honor TMPDIR)\n", tmpdir, n);

  osal_bbuf_free (&bb);

  // After free, the directory must be empty again.
  n = dir_count_files (tmpdir);
  ASSERT (n == 0,
          "Expected empty %s after free, found %i leftover file(s)\n",
          tmpdir, n);

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_free (&bb);
  tmpdir_leave (tmpdir, saved_tmpdir);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * free must release an outstanding mapping itself: mmap followed
 * directly by free, with no munmap, is legal and must leave no backing
 * file behind. A leaked mapping itself is only detectable with
 * valgrind/ASan/LSan, so run the suite under one of those as well.
 * ------------------------------------------------------------------ */

static uint64_t test_free_with_active_mapping (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  char tmpdir[] = "/tmp/bbuf_test_XXXXXX";
  char *saved_tmpdir = NULL;
  uint8_t src[1024];
  uint8_t *dst = NULL;
  size_t dstlen = 0;
  int n;

  fill_pattern (src, sizeof src, 0);

  ASSERT (tmpdir_enter (tmpdir, &saved_tmpdir) == 0,
          "Failed to set up TMPDIR\n");

  bb = osal_bbuf_new (64);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  ASSERT (osal_bbuf_append (bb, src, sizeof src) == osal_bbuf_err_NONE,
          "append failed\n");

  ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
          "mmap failed\n");
  ASSERT (dstlen == sizeof src, "Expected dstlen %zu, got %zu\n",
          sizeof src, dstlen);
  ASSERT (memcmp (dst, src, dstlen) == 0, "Content mismatch\n");

  // Deliberately no munmap. dst must not be touched after this call.
  osal_bbuf_free (&bb);
  dst = NULL;

  ASSERT (bb == NULL, "Expected bb == NULL after free\n");

  n = dir_count_files (tmpdir);
  ASSERT (n == 0,
          "Expected empty %s after free with active mapping, found %i "
          "leftover file(s)\n", tmpdir, n);

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_free (&bb);
  tmpdir_leave (tmpdir, saved_tmpdir);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * Strict byte-exact round-trip. Uses a non-trivial chunk size (31 bytes)
 * and a threshold that forces spilling early, so both the in-memory and
 * on-disk regions are validated byte-for-byte.
 * ------------------------------------------------------------------ */

static uint64_t test_byte_exact_roundtrip (void)
{
  uint64_t nfails = 0, npasses = 0;
  osal_bbuf_t *bb = NULL;
  enum { NCHUNKS = 256, CHUNK = 31 };
  static uint8_t chunk[CHUNK];
  static uint8_t expected[NCHUNKS * CHUNK];
  uint8_t *dst = NULL;
  size_t dstlen = 0;

  // Build a deterministic expected buffer of NCHUNKS * CHUNK bytes.
  for (size_t i=0; i<NCHUNKS; i++) {
    fill_pattern (chunk, sizeof chunk, i * CHUNK);
    memcpy (expected + i * CHUNK, chunk, sizeof chunk);
  }

  // Threshold chosen so the buffer spills to disk after ~4 chunks.
  bb = osal_bbuf_new (CHUNK * 4);
  ASSERT (bb != NULL, "Failed to create bbuf\n");

  for (size_t i=0; i<NCHUNKS; i++) {
    ASSERT (osal_bbuf_append (bb, expected + i * CHUNK, CHUNK)
            == osal_bbuf_err_NONE,
            "append failed at chunk %zu\n", i);
  }

  ASSERT (osal_bbuf_mmap (bb, &dst, &dstlen) == osal_bbuf_err_NONE,
          "mmap failed\n");

  ASSERT (dstlen == sizeof expected,
          "Expected dstlen %zu, got %zu\n", sizeof expected, dstlen);

  ASSERT (memcmp (dst, expected, dstlen) == 0,
          "memcmp mismatch in mapped buffer\n");

  npasses++;

cleanup:
  REPORT_ERR (bb);
  osal_bbuf_munmap (bb);
  osal_bbuf_free (&bb);
  return (nfails << 32) | npasses;
}


/* ------------------------------------------------------------------
 * Driver
 * ------------------------------------------------------------------ */

int main (int argc, char **argv)
{
  uint64_t nfails = 0;
  uint64_t npasses = 0;


  static struct {
    const char *name;
    bool selected;
    uint64_t (*fptr) (void);
  } tests[] = {

#define TEST(x)     { #x, false, x }

    TEST (test_happy_path),
    TEST (test_param_null_bb),
    TEST (test_param_null_src),
    TEST (test_param_null_mmap_args),
    TEST (test_append_zero_len),
    TEST (test_mmap_empty),
    TEST (test_threshold_exact),
    TEST (test_threshold_plus_one),
    TEST (test_threshold_zero),
    TEST (test_append_crosses_threshold),
    TEST (test_multiple_mmap),
    TEST (test_mmap_after_munmap),
    TEST (test_munmap_safe),
    TEST (test_append_after_mmap_spilled),
    TEST (test_append_after_mmap_in_ram),
    TEST (test_append_after_mmap_spill),
    TEST (test_free_null_safe),
    TEST (test_free_nulls_pointer),
    TEST (test_tmpfile_cleaned),
    TEST (test_free_with_active_mapping),
    TEST (test_byte_exact_roundtrip),

#undef TEST

  };

  static const size_t ntests = sizeof tests / sizeof tests[0];

  // Determine which tests should be selected for execution.
  for (size_t i=0; i<ntests; i++) {
    if (argc == 1) {
      tests[i].selected = true;
      continue;
    }
    if (argc > 1 && (strcmp (argv[1], "all") == 0)) {
      tests[i].selected = true;
      continue;
    }
    for (int j=1; j<argc; j++) {
      if ((strcmp (argv[j], tests[i].name) == 0)) {
        tests[i].selected = true;
      }
    }
  }

  printf ("testing osal_bbuf_t\n");
  for (size_t i=0; i<ntests; i++) {
    if (tests[i].selected) {
      fflush (stdout);
      last_rc = osal_bbuf_err_NONE;
      uint64_t rc = tests[i].fptr ();
      uint64_t test_nfails = rc >> 32;
      uint64_t test_npasses = rc & 0xffffffff;
      const char *msg = test_nfails ? "FAILED" : "PASSED";
      printf (
              "+------------------------------------------------------------+\n"
              "| %30s: %s%20s |\n"
              "+------------------------------------------------------------+\n",
              tests[i].name, msg, " ");
      nfails += test_nfails;
      npasses += test_npasses;
    }
  }
  if (nfails) {
    printf ("FAILED: %" PRIu64"/%" PRIu64 " tests failed\n",
            nfails, nfails + npasses);
  } else {
    printf ("PASSED: All %" PRIu64 " tests passed\n", nfails + npasses);
  }
  return nfails ? EXIT_FAILURE : EXIT_SUCCESS;
}
