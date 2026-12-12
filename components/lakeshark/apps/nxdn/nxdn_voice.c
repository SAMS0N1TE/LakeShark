#include "nxdn_voice.h"

#include <math.h>
#include <string.h>

#include "nxdn_vcw.h"
#include "../../../p25_phase2/upstream/mbelib.h"
#include "../../../p25_phase2/upstream/ambe.h"

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define NXDN_WORK EXT_RAM_BSS_ATTR
#else
#define NXDN_WORK
#endif

static NXDN_WORK ls_p2_mbe_parms s_cur, s_prev, s_enhanced;
static NXDN_WORK ls_p2_mbe_errs s_errors;
static float s_er;
static bool s_ready;

void nxdn_voice_reset(void)
{
    ls_p2_mbe_initMbeParms(&s_cur, &s_prev, &s_enhanced);
    ls_p2_mbe_initErrParms(&s_errors);
    s_er = 0.0f;
    s_ready = true;
}

int nxdn_voice_params(const uint8_t dibits[NXDN_VCW_DIBITS], int b[9])
{
    if (!s_ready) nxdn_voice_reset();
    const int n = nxdn_vcw_decode(dibits, b, &s_errors.E0, &s_errors.E1);
    s_er = 0.95f * s_er + 0.001064f * (float)n;
    return n;
}

bool nxdn_voice_decode(const uint8_t dibits[NXDN_VCW_DIBITS], bool clear, int16_t pcm[NXDN_PCM_SAMPLES])
{
    int b[9];
    nxdn_voice_params(dibits, b);
    memset(pcm, 0, NXDN_PCM_SAMPLES * sizeof(pcm[0]));
    const int rc = clear ? ls_p2_mbe_dequantizeAmbe2250Parms(&s_cur, &s_prev, &s_errors, b) : -1;
    if (rc != 0 || s_er > 0.096f) return false;
    float f[NXDN_PCM_SAMPLES];
    ls_p2_mbe_spectralAmpEnhance(&s_cur);
    ls_p2_mbe_synthesizeSpeechf(f, &s_cur, &s_prev, 3);
    for (int i = 0; i < NXDN_PCM_SAMPLES; i++) {
        const float v = f[i];
        pcm[i] = isfinite(v) ? (int16_t)(v > 32767.0f ? 32767.0f : v < -32767.0f ? -32767.0f : v) : 0;
    }
    ls_p2_mbe_moveMbeParms(&s_cur, &s_prev);
    return true;
}
