
#ifndef H_OSAL_ERR
#define H_OSAL_ERR


struct osal_err_t {
  int syscode;
  char sysmsg[64];

  int  libcode;
  char libmsg[64];

  char srcfile[64];
  int srcline;

  char *message;
  size_t message_len;
};

#define ERROR(e,c,...)      do { \
  (e)->syscode = errno; \
  strncpy ((e)->sysmsg, strerror (errno), (sizeof (e)->sysmsg) - 1); \
  (e)->sysmsg[(sizeof (e)->sysmsg) - 1] = 0; \
  (e)->libcode = c; \
  strncpy ((e)->libmsg, osal_err_str (c), (sizeof (e)->libmsg) - 1); \
  (e)->libmsg[(sizeof (e)->libmsg) - 1] = 0; \
  strncpy ((e)->srcfile, __FILE__, (sizeof (e)->srcfile) - 1); \
  (e)->srcfile[(sizeof (e)->srcfile) - 1] = 0; \
  (e)->srcline = __LINE__; \
  snprintf ((e)->message, (e)->message_len, __VA_ARGS__); \
} while (0)

#ifdef __cplusplus
extern "C" {
#endif

  // Register a { code, string } combination. A copy is made of the supplied
  // string. Clear the stored registrations with osal_err_registration_reset()
  bool osal_err_registration_new (int code, const char *descr);
  void osal_err_registration_reset (void);

  // Return the string corresponding to the specified error code.
  const char *osal_err_str (int code);

  // Return true if the error object has any error flags set, else return false.
  bool osal_err_chk (struct osal_err_t const *err);

  // Reset the message buffer to the specified size. Use `0` to free it
  // completely.
  bool osal_err_reset (struct osal_err_t *err, size_t msglen);

  // Print the error object. If `outf` is NULL, `stdout` is used.
  void osal_err_dump (const struct osal_err_t *err, FILE *outf);

#ifdef __cplusplus
};
#endif


#endif


