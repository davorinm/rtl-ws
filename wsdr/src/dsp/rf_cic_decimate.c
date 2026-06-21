#include <string.h>
#include <complex.h>

#include "rf_cic_decimate.h"
#include "dsp_common.h"

/**
 * Decimate a complex input stream using a CIC (Cascaded Integrator-Comb) filter.
 *
 * Parameters:
 *   R                Decimation factor. One output sample is produced for
 *                    every R input samples.
 *   src              Input complex sample buffer.
 *   src_len          Number of input samples available in src.
 *   dst              Output buffer for decimated samples.
 *   dst_len          Maximum number of output samples that can be written.
 *   delay            Persistent CIC filter state (integrator/comb delays)
 *                    preserved between calls.
 *   processed_input  Returns the number of input samples consumed.
 *   processed_output Returns the number of output samples produced.
 *
 * Description:
 *   Processes complex input samples through a CIC decimation filter with
 *   decimation factor R. The function supports block-based streaming
 *   operation by maintaining filter state in 'delay'. Processing stops
 *   when either all input samples are consumed or the output buffer is full.
 */
void cic_decimate(int R,
                  const cmplx_dbl *src,
                  int src_len,
                  cmplx_dbl *dst,
                  int dst_len,
                  struct cic_delay_line *delay,
                  int *processed_input,
                  int *processed_output)
{
    int src_idx;
    int dst_idx = 0;

    cmplx_dbl integrator_prev_out = delay->integrator_prev_out;
    cmplx_dbl comb_prev_in        = delay->comb_prev_in;

    *processed_input = 0;
    *processed_output = 0;

    for (src_idx = 0; src_idx < src_len; src_idx++)
    {
        cmplx_dbl integrator_curr_out;

        /* Integrator: y[n] = y[n-1] + x[n] */
        add_cmplx_s32(src[src_idx],
                      integrator_prev_out,
                      integrator_curr_out);

        integrator_prev_out = integrator_curr_out;

        /* Decimation phase accumulator */
        delay->decim_phase++;

        if (delay->decim_phase >= R)
        {
            /* Output buffer full */
            if (dst_idx >= dst_len)
                break;

            delay->decim_phase = 0;

            /* Comb: y[m] = x[m] - x[m-1] */
            sub_cmplx_s32(integrator_curr_out,
                          comb_prev_in,
                          dst[dst_idx]);

            comb_prev_in = integrator_curr_out;
            dst_idx++;
        }
    }

    delay->integrator_prev_out = integrator_prev_out;
    delay->comb_prev_in = comb_prev_in;

    *processed_input = src_idx;
    *processed_output = dst_idx;
}
