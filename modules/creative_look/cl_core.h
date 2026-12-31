/*
 * Pure helper logic for the Pilot Creative Look module (.a7look parsing,
 * FNV-1a integrity values, six-slot grid image assembly and slot persistence).
 * No Pilot hardware APIs are referenced here so host tests can exercise it.
 *
 * .a7look format reference: jackZhou-a7c2-tools src/looks/looktool/lookfile.py
 * and native.py (1215 B = three 405-value int7 planes in -64..63).
 */
#ifndef CL_CORE_H
#define CL_CORE_H

#include <stddef.h>
#include <stdint.h>

#define CL_SLOTS             6
#define CL_TABLE_BYTES       1215u
#define CL_GRID_IMAGE_BYTES  (32u + CL_SLOTS * CL_TABLE_BYTES) /* 7322 */
#define CL_PREFIX_MAGIC      0x364C3741u
#define CL_PREFIX_VERSION    0x00010006u
#define CL_FILTER_NAME_CAP   64u   /* max 63 UTF-8 bytes + NUL */
#define CL_FILE_NAME_CAP     96u

/* Parse a compiled .a7look JSON document.
 * Returns 1 on success and fills filter_name (UTF-8, <=63 bytes, not the file
 * name) and table_out (1215 bytes). Returns 0 on failure and writes a short
 * ASCII reason into err when non-NULL. */
int cl_parse_a7look(const uint8_t *buf, size_t len,
                    char *filter_name, size_t name_cap,
                    uint8_t table_out[CL_TABLE_BYTES],
                    char *err, size_t err_cap);

/* Extract edit_native.fitted.gamma_7806_y (128 monotone ordinates 0..0x3ffff,
 * starting at 0 and ending >0). Returns 1 on success, 0 if absent or invalid.
 * Explicitly selects "fitted" (never "baseline" which has the same field name). */
int cl_parse_gamma_y(const uint8_t *buf, size_t len, uint32_t out_y[128]);

/* Extract edit_native.fitted matrix coefficients (16x6 int16, pre-shift >>2)
 * and cc1_direct_raw (8 signed ints). Returns 1 on success, 0 otherwise. */
int cl_parse_native_mat_cc(const uint8_t *buf, size_t len, int16_t coeff_out[96], int32_t cc_out[8]);

/* Returns 1 when the document is schema a7c2-creative-look/2 (residual grid
 * that REQUIRES edit_native parameters), 0 otherwise (/1 or unknown). */
int cl_a7look_is_v2(const uint8_t *buf, size_t len);

/* Parse edit_native from a window that does not start at the JSON document
 * start (e.g. the tail of a huge file). Returns bit0 = gamma parsed,
 * bit1 = matrix/cc parsed; 3 = both. */
int cl_parse_edit_native_tail(const uint8_t *buf, size_t len,
                              uint32_t gamma_y[128], int16_t coeff[96], int32_t cc[8]);

/* FNV-1a 32-bit (offset basis 2166136261, prime 16777619), same as six.fnv. */
uint32_t cl_fnv1a32(const uint8_t *data, size_t len);

/* Build the contiguous 7322-byte CP image at 0x110000: 32-byte header
 * (magic, version, 6 FNVs) followed by six 1215-byte grids.
 * slot_tables[i] == NULL leaves slot i dormant (zero grid + zero-grid FNV).
 * Returns a six-bit active mask. */
uint32_t cl_build_grid_image(const uint8_t *const slot_tables[CL_SLOTS],
                             uint8_t out[CL_GRID_IMAGE_BYTES]);

/* Persist the selected file names (empty string = default/stock slot).
 * Six newline-separated file names. Returns 1 on success. */
int cl_serialize_slots(const char names[CL_SLOTS][CL_FILE_NAME_CAP],
                       char *out, size_t out_cap);
void cl_parse_slots(const char *text,
                    char names[CL_SLOTS][CL_FILE_NAME_CAP]);

/* Sanitize a file name chosen from FindFirst results: must end with .a7look
 * (case-insensitive), contain no path separator or control characters. */
int cl_valid_a7look_filename(const char *name);

#endif /* CL_CORE_H */
