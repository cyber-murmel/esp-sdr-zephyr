/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The capture app's placement rules (zsdr_place.h), for its sources (ZSDR_PLACE_SCOPE
 * capture, here and as multiapp's extension), ahead of the SoC's. Pins marked "as before" keep
 * data where it was, each a candidate for a measured change (doc/dev/code-placement.md).
 */

/* As before: the FFT's work arrays in the DRAM image. */
#define ZSDR_PIN_DATA_capture_re  ZSDR_DEFAULT
#define ZSDR_PIN_DATA_capture_im  ZSDR_DEFAULT
#define ZSDR_PIN_DATA_capture_psd ZSDR_DEFAULT
