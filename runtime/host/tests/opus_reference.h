#include <opus/opus.h>
#include <stdint.h>

static int opus_reference_packet(unsigned channels, uint8_t packet[1502], int16_t reference[1920])
{
    int16_t signal[1920];
    for (unsigned i = 0; i < 1920; ++i)
        signal[i] = (int16_t)((int)((i * (channels + 3) * 97) % 14000) - 7000);
    int error;
    OpusEncoder *enc = opus_encoder_create(48000, channels, OPUS_APPLICATION_AUDIO, &error);
    if (!enc)
        return -1;
    int n = opus_encode(enc, signal, 960, packet + 2, 1500);
    opus_encoder_destroy(enc);
    if (n < 1)
        return -1;
    OpusDecoder *dec = opus_decoder_create(48000, channels, &error);
    if (!dec)
        return -1;
    int samples = opus_decode(dec, packet + 2, n, reference, 960, 0);
    opus_decoder_destroy(dec);
    return samples == 960 ? n : -1;
}

static inline int opus_reference_repeat(unsigned channels, const uint8_t *packet, int n, int16_t *reference)
{
    int error;
    OpusDecoder *dec = opus_decoder_create(48000, (int)channels, &error);
    if (!dec)
        return 0;
    int valid = opus_decode(dec, packet + 2, n, reference, 960, 0) == 960 &&
                opus_decode(dec, packet + 2, n, reference, 960, 0) == 960;
    opus_decoder_destroy(dec);
    return valid;
}
