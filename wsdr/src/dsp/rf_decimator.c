#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <math.h>

#include "rf_decimator.h"
#include "resample.h"
#include "rf_cic_decimate.h"
#include "../tools/helpers.h"

typedef struct rf_decimator
{
    pthread_mutex_t mutex;
    rf_decimator_callback callback;

    int sample_rate;
    int down_factor;

    cmplx_dbl *input_signal;
    int input_signal_len;
    int input_signal_count;

    cmplx_dbl *output_signal;
    int output_signal_len;
    int output_signal_count;

    struct cic_delay_line delay;
} rf_decimator;

static rf_decimator *decim = NULL;

void rf_decimator_init(rf_decimator_callback callback)
{
    decim = (rf_decimator *)calloc(1, sizeof(rf_decimator));
    pthread_mutex_init(&(decim->mutex), NULL);
    decim->callback = callback;
}

int rf_decimator_set_parameters(int sample_rate,
                                int buffer_size,
                                int target_rate)
{
    int r = -1;

    pthread_mutex_lock(&(decim->mutex));

    if (sample_rate > 0 && target_rate > 0)
    {
        int down_factor = sample_rate / target_rate;

        if (down_factor < 1)
            down_factor = 1;

        if (decim->sample_rate != sample_rate ||
            decim->down_factor != down_factor)
        {
            cmplx_dbl *new_input;
            cmplx_dbl *new_output;

            DEBUG("Setting RF decimator params: sample_rate=%d down_factor=%d\n",
                  sample_rate,
                  down_factor);

            /*
             * output buffer contains one callback block
             */
            decim->output_signal_len = buffer_size;

            /*
             * input buffer must hold enough data
             * to generate one output block
             */
            decim->input_signal_len =
                decim->output_signal_len * down_factor;

            new_output = realloc(decim->output_signal,
                                 decim->output_signal_len *
                                     sizeof(cmplx_dbl));

            if (!new_output)
                goto exit;

            new_input = realloc(decim->input_signal,
                                decim->input_signal_len *
                                    sizeof(cmplx_dbl));

            if (!new_input)
                goto exit;

            decim->output_signal = new_output;
            decim->input_signal = new_input;

            decim->sample_rate = sample_rate;
            decim->down_factor = down_factor;

            decim->input_signal_count = 0;
            decim->output_signal_count = 0;

            memset(&decim->delay, 0, sizeof(decim->delay));
        }

        r = 0;
    }

exit:
    pthread_mutex_unlock(&(decim->mutex));
    return r;
}

int rf_decimator_decimate(const cmplx_dbl *complex_signal,
                          int complex_signal_len)
{
    int processed_input = 0;
    int processed_output = 0;
    int callback_needed = 0;

    pthread_mutex_lock(&(decim->mutex));

    /*
     * Prevent buffer overflow.
     */
    if ((decim->input_signal_count + complex_signal_len) >
        decim->input_signal_len)
    {
        pthread_mutex_unlock(&(decim->mutex));

        ERROR("RF decimator input buffer overflow\n");
        return -1;
    }

    memcpy(decim->input_signal + decim->input_signal_count,
           complex_signal,
           complex_signal_len * sizeof(cmplx_dbl));

    decim->input_signal_count += complex_signal_len;

    /*
     * Process whenever enough samples exist
     * to generate at least one output sample.
     */
    if (decim->input_signal_count >= decim->down_factor)
    {
        cic_decimate(decim->down_factor,
                     decim->input_signal,
                     decim->input_signal_count,
                     decim->output_signal +
                         decim->output_signal_count,
                     decim->output_signal_len -
                         decim->output_signal_count,
                     &(decim->delay),
                     &processed_input,
                     &processed_output);

        /*
         * Remove consumed samples.
         */
        if (processed_input > 0)
        {
            memmove(decim->input_signal,
                    decim->input_signal + processed_input,
                    (decim->input_signal_count -
                     processed_input) *
                        sizeof(cmplx_dbl));

            decim->input_signal_count -= processed_input;
        }

        decim->output_signal_count += processed_output;
    }

    if (decim->output_signal_count >=
        decim->output_signal_len)
    {
        callback_needed = 1;
    }

    pthread_mutex_unlock(&(decim->mutex));

    /*
     * Never invoke callbacks while holding mutex.
     */
    if (callback_needed)
    {
        decim->callback(decim->output_signal,
                        decim->output_signal_len);

        pthread_mutex_lock(&(decim->mutex));
        decim->output_signal_count = 0;
        pthread_mutex_unlock(&(decim->mutex));
    }

    return 0;
}

void rf_decimator_free()
{
    pthread_mutex_destroy(&(decim->mutex));
    decim->callback = NULL;
    free(decim->input_signal);
    free(decim->output_signal);
    free(decim);
}