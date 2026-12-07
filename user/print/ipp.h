#ifndef AURORA_IPP_H
#define AURORA_IPP_H
/* 2.4: the IPP/1.1 messages Aurora's printing needs (RFC 8010/8011):
 * building a Print-Job request and reading a response. Portable (the
 * host tests build it). */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define IPP_OP_PRINT_JOB 0x0002
#define IPP_TAG_OPERATION 0x01
#define IPP_TAG_JOB 0x02
#define IPP_TAG_END 0x03
#define IPP_TAG_INTEGER 0x21
#define IPP_TAG_ENUM 0x23
#define IPP_TAG_NAME 0x42
#define IPP_TAG_URI 0x45
#define IPP_TAG_CHARSET 0x47
#define IPP_TAG_LANGUAGE 0x48
#define IPP_TAG_MIMETYPE 0x49
#define IPP_TAG_KEYWORD 0x44
#define IPP_TAG_TEXT 0x41

/* The request header (everything before the document data); returns its
 * length, or 0 if it does not fit or a value is longer than 1023 bytes. */
size_t ipp_print_job(uint8_t *out, size_t cap, uint32_t request_id, const char *printer_uri, const char *user,
                     const char *job_name, const char *format);

struct ipp_response {
    uint16_t version, status;   /* status 0x0000..0x00FF: successful */
    uint32_t request_id;
    int32_t job_id;             /* -1 if absent */
    int32_t job_state;          /* -1 if absent */
    char message[128];          /* status-message, if any */
};
/* false if the bytes are not a well-formed IPP response. */
bool ipp_parse_response(const uint8_t *in, size_t len, struct ipp_response *r);
/* Splits ipp://host[:port]/path (or http://); port defaults to 631. */
bool ipp_split_uri(const char *uri, char *host, size_t hcap, uint16_t *port, char *path, size_t pcap);

#endif
