#ifndef DECODERS_H
#define DECODERS_H

#include <stdbool.h>

#include "cjson/cJSON.h"

/* The analog video decoders of a DVR (Nextchip NVP61xx/NVP1918, TechPoint
 * TP28xx, Conexant CX2684x): which chip, on which bus, what its inputs see,
 * and -- when none answers -- what on the board may be keeping it silent.
 * Passive: reads, and the page register a probe selects is put back.
 * NULL on a SoC with no analog video input. */
cJSON *detect_video_decoders(void);

/* True for the SoCs the default report probes for decoders. */
bool soc_has_analog_vi(void);

/* `ipctool decoder [--release-reset] [--json]` */
int decoder_cmd(int argc, char **argv);

#endif /* DECODERS_H */
