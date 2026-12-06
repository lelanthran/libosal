
#ifndef H_OSAL_BBUF
#define H_OSAL_BBUF


typedef struct osal_bbuf_t osal_bbuf_t;

/* *****************************************************************************
 *  A buffer backed by a diskfile. Once the buffer exceeds the threshold, the
 * remaining data is stored on disk.
 *
 *  The file is created in $TMPDIR, with a fallback to /tmp. The buffer should
 * not be used to store sensitive material.
 *
 *  Upon destruction all resources associated with an instance of a bbuf_t are
 * released.
 */

enum osal_bbuf_err_t {
  osal_bbuf_err_NONE = 0,
  osal_bbuf_err_PARAM,
  osal_bbuf_err_OOM,
  osal_bbuf_err_FILE_OPEN,
  osal_bbuf_err_FILE_READ,
  osal_bbuf_err_FILE_WRITE,
  osal_bbuf_err_FILE_MAP,
  osal_bbuf_err_UNKNOWN,
  osal_bbuf_err_STATE,
};

#ifdef __cplusplus
extern "C" {
#endif

  // TODO: Need a way to retrieve chunks at a time, or a single byte at a time


  //  Allocate and free a bbuf_t.
  osal_bbuf_t *osal_bbuf_new (size_t threshold);
  void osal_bbuf_free (osal_bbuf_t **bb);

  //  Append the specified data to the bbuf_t. The data is copied. On success
  // zero is returned. On error a non-zero error code is returned. The most
  // recent error message can be retrieved using osal_bbuf_strerror().
  //  Additionally, the caller can examine errno for the actual OS errorcode.
  enum osal_bbuf_err_t osal_bbuf_append (osal_bbuf_t *bb,
                                         const uint8_t *src, size_t src_len);

  //  Retrieve the entire buffer in a single contiguous block. On success zero is
  // returned. On error a non-zero error code is returned. The most recent error
  // message can be retrieved using osal_bbuf_strerror(). The caller can dispose
  // of the address returned in dst using osal_bbuf_munmap().
  //  Additionally, the caller can examine errno for the actual OS errorcode.
  enum osal_bbuf_err_t osal_bbuf_mmap (osal_bbuf_t *bb,
                                       uint8_t **dst, size_t *dst_len);

  // This is optional; if it is not called, the _free() will call it.
  void osal_bbuf_munmap (osal_bbuf_t *bb);

  //  Retrieves the most recent error message. The caller must not free the
  // returned value.
  const char *osal_bbuf_errstr (const osal_bbuf_t *bb);

  //  Returns the most recent error code.
  enum osal_bbuf_err_t osal_bbuf_errcode (const osal_bbuf_t *bb);



#ifdef __cplusplus
};
#endif


#endif


