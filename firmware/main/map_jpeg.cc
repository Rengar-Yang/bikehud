#include "map_jpeg.h"

#include <string.h>

#include "esp_jpeg_dec.h"
#include "esp_log.h"

static const char *TAG = "jpeg";

bool map_decode_jpeg(const uint8_t *jpg, int len, uint8_t *out, int out_cap, int *w, int *h, int *stride)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t dec = NULL;
    if (jpeg_dec_open(&config, &dec) != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg open failed");
        return false;
    }

    jpeg_dec_io_t io;
    memset(&io, 0, sizeof(io));
    io.inbuf = (uint8_t *)jpg;
    io.inbuf_len = len;

    jpeg_dec_header_info_t info;
    memset(&info, 0, sizeof(info));
    if (jpeg_dec_parse_header(dec, &io, &info) != JPEG_ERR_OK || info.width == 0 || info.height == 0) {
        ESP_LOGE(TAG, "jpeg header failed");
        jpeg_dec_close(dec);
        return false;
    }

    int need = 0;
    if (jpeg_dec_get_outbuf_len(dec, &need) != JPEG_ERR_OK || need <= 0 || need > out_cap) {
        ESP_LOGE(TAG, "jpeg out len %d cap %d", need, out_cap);
        jpeg_dec_close(dec);
        return false;
    }

    io.outbuf = out;
    jpeg_error_t ret = jpeg_dec_process(dec, &io);
    jpeg_dec_close(dec);
    if (ret != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg decode %d", ret);
        return false;
    }

    *w = info.width;
    *h = info.height;
    *stride = need / info.height;
    if (*stride < info.width * 2) {
        *stride = info.width * 2;
    }
    ESP_LOGI(TAG, "decoded %dx%d stride %d", *w, *h, *stride);
    return true;
}
