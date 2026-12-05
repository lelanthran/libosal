#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "osal_err.h"

#define PERROR(...)   do { \
  printf ("%s:%i: [%s()]: ", __FILE__, __LINE__, __func__); \
  printf (__VA_ARGS__); \
} while (0)


// Not much of a test, this...
int main (void)
{
  int ret = EXIT_FAILURE;

  struct osal_err_t err = {};

  for (int i=1; i<2; i++) {
    char tmp[50];
    snprintf (tmp, sizeof tmp, "code %i", i);
    osal_err_registration_new (i, tmp);
  }

  if (!(osal_err_reset (&err, 30))) {
    PERROR ("Failed to reset the error object");
    goto cleanup;
  }

  for (int i=1; i<4; i++) {
    ERROR (&err, i, "Testing the error %i", i);
    osal_err_dump (&err, NULL);
  }

  osal_err_reset (&err, 0);

  ret = EXIT_SUCCESS;
cleanup:
  osal_err_registration_reset ();
  return ret;
}
