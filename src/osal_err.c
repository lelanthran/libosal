#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>


#include "osal_err.h"


static char *lstrcpy (const char *src)
{
  if (!src)
    return NULL;

  size_t slen = strlen (src);

  char *ret = malloc (slen + 1);
  if (!ret)
    return NULL;

  strcpy (ret, src);
  return ret;
}

struct code_string_t {
  int code;
  char *string;
};

static struct code_string_t *g_code_strings = NULL;
static size_t g_code_strings_count = 0;
static size_t g_code_strings_capacity = 0;

static bool code_string_extend (void)
{
  bool error = true;
  struct code_string_t *tmp = NULL;

  if (g_code_strings_count < g_code_strings_capacity)
    return true;

  size_t newcap = (g_code_strings_capacity + 1) * 2;

  if (!(tmp = realloc (g_code_strings, (sizeof *g_code_strings * newcap) + 1)))
    goto cleanup;

  g_code_strings = tmp;
  tmp = NULL;
  g_code_strings_capacity = newcap;

  error = false;
cleanup:
  free (tmp);
  return !error;
}

bool osal_err_registration_new (int code, const char *descr)
{
  bool error = true;
  char *tmp = NULL;

  if (!code_string_extend ())
    goto cleanup;

  if (!(tmp = lstrcpy (descr)))
    goto cleanup;

  g_code_strings[g_code_strings_count].code = code;
  g_code_strings[g_code_strings_count].string = tmp;
  g_code_strings_count++;

  error = false;
cleanup:
  if (error) {
    free (tmp);
  }
  return !error;
}

void osal_err_registration_reset (void)
{
  for (size_t i=0; i < g_code_strings_count; i++) {
    free (g_code_strings[i].string);
  }
  free (g_code_strings);
  g_code_strings = NULL;
  g_code_strings_count = 0;
  g_code_strings_capacity = 0;
}

const char *osal_err_str (int code)
{
  static char unknown[32];

  for (size_t i=0; i < g_code_strings_count; i++) {
    if (code == g_code_strings[i].code) {
      return g_code_strings[i].string;
    }
  }

  snprintf (unknown, sizeof unknown, "%i: Unknown code", code);
  return unknown;
}


bool osal_err_chk (struct osal_err_t const *err)
{
  return err->libcode || err->syscode ? true : false;
}

bool osal_err_reset (struct osal_err_t *err, size_t msglen)
{
  free (err->message);
  memset (err, 0, sizeof *err);
  if (!msglen) {
    return true;
  }

  err->message_len = msglen;
  if (!(err->message = calloc (1, err->message_len))) {
    err->message_len = 0;
    return false;
  }
  return true;
}

void osal_err_dump (const struct osal_err_t *err, FILE *outf)
{
  if (!outf)
    outf = stdout;
  if (!err) {
    fprintf (outf, "NULL error object\n");
    return;
  }

  fprintf (outf,
           "srcfile:        [%s]\n"
           "srcline:        [%i]\n"
           "syserr:         [%i]\n"
           "sysmsg:         [%s]\n"
           "liberr:         [%i]\n"
           "libmsg:         [%s]\n"
           "msglen:         [%zu]\n"
           "message:        [%s]\n",
           err->srcfile, err->srcline,
           err->syscode, err->sysmsg,
           err->libcode, err->libmsg,
           err->message_len, err->message);
}

