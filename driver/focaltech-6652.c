/*
 * FocalTech FT9362 (2808:6652) fingerprint driver for libfprint
 *
 * Protocol reverse-engineered on Samsung Galaxy Book3 (750XFH).
 * Uses the LGPL-2.1-or-later CNN matcher from shokerplz/ft9362-driver.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#define FP_COMPONENT "focaltech6652"

#include "drivers_api.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FT_USE_GLIB
#include "focaltech_nn_match.h"

/* USB device constants */
#define FT6652_VID       0x2808
#define FT6652_PID       0x6652
#define FT6652_EP_OUT    (0x03 | FPI_USB_ENDPOINT_OUT)
#define FT6652_EP_IN     (0x81 | FPI_USB_ENDPOINT_IN)
#define FT6652_TIMEOUT   1000

/* Frame geometry (confirmed via neighbor-correlation analysis) */
#define FT6652_FRAME_H      80
#define FT6652_FRAME_W      64
#define FT6652_FRAME_PIXELS (FT6652_FRAME_H * FT6652_FRAME_W)
#define FT6652_FRAME_BYTES  (FT6652_FRAME_PIXELS * 2)

#define FT6652_DEFAULT_DAC  0x40
#define FT6652_CALIB_FRAMES 5
#define FT6652_POLL_MS      100

/* Touch detection thresholds (empirical, SNR ~8.5x on 750XFH) */
#define FT6652_MIN_MEAN_DELTA  35.0f
#define FT6652_MIN_P95_DELTA   80.0f

#define NR_ENROLL_STAGES       15

/* Serialization header for print data */
#define FT_NN_SERIAL_MAGIC     0x464E4E01  /* "FNN\x01" */
#define FT_NN_SERIAL_VERSION   1

typedef struct
{
  uint32_t magic;
  uint32_t version;
  uint32_t num_templates;
  uint32_t template_size;
} FtNNSerialHeader;

struct _FpiDeviceFocaltech6652
{
  FpDevice         parent;

  gboolean         deactivating;
  gboolean         finger_on_sensor;
  guint            poll_timeout_id;

  gboolean         has_baseline;
  gfloat           baseline[FT6652_FRAME_PIXELS];

  FtNNMatchContext match_ctx;

  FtNNTemplate    *enroll_templates;
  gint             enroll_count;
  gint             enroll_stage;

  FtNNTemplate    *verify_templates;
  gint             verify_count;
};

G_DECLARE_FINAL_TYPE (FpiDeviceFocaltech6652, fpi_device_focaltech6652,
                      FPI, DEVICE_FOCALTECH6652, FpDevice);
G_DEFINE_TYPE (FpiDeviceFocaltech6652, fpi_device_focaltech6652, FP_TYPE_DEVICE);

/* ---- Low-level synchronous USB helpers ---- */

static gboolean
ft6652_write (FpDevice     *dev,
              const guint8 *data,
              gsize         len,
              GError      **error)
{
  g_autoptr(FpiUsbTransfer) t = fpi_usb_transfer_new (dev);

  fpi_usb_transfer_fill_bulk_full (t, FT6652_EP_OUT,
                                   g_memdup2 (data, len), len, g_free);
  return fpi_usb_transfer_submit_sync (t, FT6652_TIMEOUT, error);
}

static gboolean
ft6652_read (FpDevice *dev,
             guint8   *buf,
             gsize     len,
             GError  **error)
{
  g_autoptr(FpiUsbTransfer) t = fpi_usb_transfer_new (dev);

  fpi_usb_transfer_fill_bulk (t, FT6652_EP_IN, len);
  if (!fpi_usb_transfer_submit_sync (t, FT6652_TIMEOUT, error))
    return FALSE;

  if (t->actual_length < (gssize) len)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_PARTIAL_INPUT,
                   "Short USB read: got %" G_GSSIZE_FORMAT ", expected %" G_GSIZE_FORMAT,
                   t->actual_length, len);
      return FALSE;
    }

  memcpy (buf, t->buffer, len);
  return TRUE;
}

static gboolean
ft6652_write_reg8 (FpDevice *dev, guint8 reg, guint8 val, GError **error)
{
  const guint8 cmd[4] = { 0x09, 0xF6, reg, val };
  return ft6652_write (dev, cmd, sizeof (cmd), error);
}

static gboolean
ft6652_read_reg8 (FpDevice *dev, guint8 reg, guint8 *out, GError **error)
{
  const guint8 cmd[5] = { 0x08, 0xF7, reg, 0x00, 0x00 };
  if (!ft6652_write (dev, cmd, sizeof (cmd), error))
    return FALSE;
  return ft6652_read (dev, out, 1, error);
}

static gboolean
ft6652_write_reg16 (FpDevice *dev, guint16 addr, guint16 val, GError **error)
{
  const guint8 cmd[8] = {
    0x05, 0xFA,
    (addr >> 8) & 0xFF, addr & 0xFF,
    0x00, 0x01,
    (val >> 8) & 0xFF, val & 0xFF,
  };
  return ft6652_write (dev, cmd, sizeof (cmd), error);
}

static gboolean
ft6652_read_reg16 (FpDevice *dev, guint16 addr, guint16 *out, GError **error)
{
  const guint8 cmd[6] = {
    0x04, 0xFB,
    (addr >> 8) & 0xFF, addr & 0xFF,
    0x00, 0x01,
  };
  guint8 rx[2];

  if (!ft6652_write (dev, cmd, sizeof (cmd), error))
    return FALSE;
  if (!ft6652_read (dev, rx, sizeof (rx), error))
    return FALSE;

  *out = ((guint16) rx[0] << 8) | rx[1];
  return TRUE;
}

static gboolean
ft6652_cmd (FpDevice *dev, guint8 opcode, GError **error)
{
  const guint8 pkt[3] = { opcode, (guint8) (~opcode), 0x00 };
  return ft6652_write (dev, pkt, sizeof (pkt), error);
}

static gboolean
ft6652_init_sensor (FpDevice *dev, GError **error)
{
  static const guint8 cmd_4c[4] = { 0x4C, 0x00, 0x00, 0x00 };
  static const guint8 cmd_wake[4] = { 0x44, 0x80, 0x00, 0x00 };
  guint8 rx[4];
  guint8 rev = 0, status = 0;
  guint16 chip_id = 0;

  if (!ft6652_write (dev, cmd_4c, sizeof (cmd_4c), error) ||
      !ft6652_read (dev, rx, sizeof (rx), error))
    return FALSE;

  /* Critical cold-boot wake command for 2808:6652 bridge */
  if (!ft6652_write (dev, cmd_wake, sizeof (cmd_wake), error))
    return FALSE;
  g_usleep (20000);

  if (!ft6652_write (dev, cmd_4c, sizeof (cmd_4c), error) ||
      !ft6652_read (dev, rx, sizeof (rx), error))
    return FALSE;

  if (!ft6652_read_reg8 (dev, 0x9B, &rev, error))
    return FALSE;
  if (!ft6652_write_reg16 (dev, 0x9A84, 0xFFFF, error))
    return FALSE;
  if (!ft6652_cmd (dev, 0x5A, error) ||
      !ft6652_read_reg8 (dev, 0x80, &status, error))
    return FALSE;
  if (status != 0x50 && !ft6652_cmd (dev, 0xC0, error))
    return FALSE;
  if (!ft6652_cmd (dev, 0xA5, error))
    return FALSE;

  if (!ft6652_read_reg16 (dev, 0x9A8B, &chip_id, error))
    return FALSE;

  if (chip_id != 0x9362)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Unexpected FT9362 chip ID: 0x%04x (expected 0x9362)", chip_id);
      return FALSE;
    }

  fp_info ("FT6652 initialized: chip_id=0x%04x rev=0x%02x status=0x%02x",
           chip_id, rev, status);
  return TRUE;
}

static gboolean
ft6652_capture_frame (FpDevice *dev, guint16 *pixels, GError **error)
{
  static const guint8 cmd_burst[6] = { 0x06, 0xF9, 0x9A, 0x05, 0x14, 0x00 };
  g_autofree guint8 *raw = g_malloc (FT6652_FRAME_BYTES);
  guint8 status = 0;

  if (!ft6652_write_reg16 (dev, 0x9801, 0xFC80 | FT6652_DEFAULT_DAC, error) ||
      !ft6652_write_reg16 (dev, 0x9800, 0x4FFE, error) ||
      !ft6652_write_reg16 (dev, 0x9804, 0x27CA, error) ||
      !ft6652_write_reg16 (dev, 0x9806, 0x04BB, error) ||
      !ft6652_write_reg16 (dev, 0x980A, 0x0483, error) ||
      !ft6652_write_reg16 (dev, 0x980B, 0x0208, error) ||
      !ft6652_write_reg16 (dev, 0x9807, 0x12A1, error) ||
      !ft6652_write_reg16 (dev, 0x9887, 0x0002, error) ||
      !ft6652_cmd (dev, 0xC4, error))
    return FALSE;

  for (gint i = 0; i < 50; i++)
    {
      if (!ft6652_read_reg8 (dev, 0x80, &status, error))
        return FALSE;
      if (status & 0x04)
        break;
      g_usleep (5000);
    }

  if (!(status & 0x04))
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "FT6652 scan timed out (status=0x%02x)", status);
      return FALSE;
    }

  if (!ft6652_write_reg16 (dev, 0x9800, 0x4FFF, error) ||
      !ft6652_write (dev, cmd_burst, sizeof (cmd_burst), error) ||
      !ft6652_read (dev, raw, FT6652_FRAME_BYTES, error))
    return FALSE;

  /* Cleanup and return to idle (always pass a valid GError** to submit_sync) */
  {
    g_autoptr(GError) ignore_err = NULL;

    ft6652_write_reg16 (dev, 0x9A84, 0x0020, &ignore_err);
    g_clear_error (&ignore_err);
    ft6652_cmd (dev, 0x5A, &ignore_err);
    g_clear_error (&ignore_err);
    ft6652_read_reg8 (dev, 0x80, &status, &ignore_err);
    g_clear_error (&ignore_err);
    ft6652_cmd (dev, 0xC0, &ignore_err);
    g_clear_error (&ignore_err);
    ft6652_cmd (dev, 0xA5, &ignore_err);
  }

  for (gsize i = 0; i < FT6652_FRAME_PIXELS; i++)
    pixels[i] = ((guint16) raw[i * 2] << 8) | raw[i * 2 + 1];

  return TRUE;
}

/* ---- FPN calibration & NN preprocessing ---- */

static int
cmp_float (const void *a, const void *b)
{
  gfloat fa = *(const gfloat *) a;
  gfloat fb = *(const gfloat *) b;
  return (fa > fb) - (fa < fb);
}

static gboolean
ft6652_calibrate_fpn (FpiDeviceFocaltech6652 *self, GError **error)
{
  FpDevice *dev = FP_DEVICE (self);
  g_autofree guint16 *buf = g_malloc (FT6652_CALIB_FRAMES * FT6652_FRAME_PIXELS * sizeof (guint16));
  gfloat vals[FT6652_CALIB_FRAMES];

  for (gint f = 0; f < FT6652_CALIB_FRAMES; f++)
    {
      if (!ft6652_capture_frame (dev, buf + f * FT6652_FRAME_PIXELS, error))
        return FALSE;
    }

  for (gsize i = 0; i < FT6652_FRAME_PIXELS; i++)
    {
      for (gint f = 0; f < FT6652_CALIB_FRAMES; f++)
        vals[f] = (gfloat) buf[f * FT6652_FRAME_PIXELS + i];
      qsort (vals, FT6652_CALIB_FRAMES, sizeof (gfloat), cmp_float);
      self->baseline[i] = vals[FT6652_CALIB_FRAMES / 2];
    }

  self->has_baseline = TRUE;
  fp_dbg ("FT6652 median FPN baseline calibrated (%d frames)", FT6652_CALIB_FRAMES);
  return TRUE;
}

static gboolean
ft6652_measure_touch (FpiDeviceFocaltech6652 *self,
                      const guint16          *pixels,
                      gfloat                 *delta_out)
{
  g_autofree gfloat *sorted = g_malloc (FT6652_FRAME_PIXELS * sizeof (gfloat));
  gdouble sum = 0.0;

  for (gsize i = 0; i < FT6652_FRAME_PIXELS; i++)
    {
      gfloat d = self->baseline[i] - (gfloat) pixels[i];
      delta_out[i] = d;
      sorted[i] = d;
      sum += d;
    }

  qsort (sorted, FT6652_FRAME_PIXELS, sizeof (gfloat), cmp_float);
  gfloat mean_d = (gfloat) (sum / FT6652_FRAME_PIXELS);
  gfloat p95_d = sorted[(gsize) (FT6652_FRAME_PIXELS * 0.95)];

  return (mean_d >= FT6652_MIN_MEAN_DELTA) && (p95_d >= FT6652_MIN_P95_DELTA);
}

static void
median_filter_3x3 (const gfloat *in, gfloat *out, gint h, gint w)
{
  gfloat win[9];

  for (gint y = 0; y < h; y++)
    {
      for (gint x = 0; x < w; x++)
        {
          gint count = 0;
          for (gint dy = -1; dy <= 1; dy++)
            {
              for (gint dx = -1; dx <= 1; dx++)
                {
                  gint ny = y + dy;
                  gint nx = x + dx;
                  if (ny >= 0 && ny < h && nx >= 0 && nx < w)
                    win[count++] = in[ny * w + nx];
                }
            }
          qsort (win, count, sizeof (gfloat), cmp_float);
          out[y * w + x] = win[count / 2];
        }
    }
}

/* Center-crop 80x64 FPN-subtracted frame into 76x40 float [0, 1] matching ft_nn_process_raw:
 * 3x3 median filter + 5th..95th percentile contrast stretch (ridges = bright). */
static void
ft6652_to_nn_input (const gfloat *delta, gfloat *nn_out)
{
  const gint y0 = (FT6652_FRAME_H - FT_NN_INPUT_HEIGHT) / 2;
  const gint x0 = (FT6652_FRAME_W - FT_NN_INPUT_WIDTH) / 2;
  gfloat cropped[FT_NN_INPUT_SIZE];
  gfloat filtered[FT_NN_INPUT_SIZE];
  gfloat sorted[FT_NN_INPUT_SIZE];

  for (gint y = 0; y < FT_NN_INPUT_HEIGHT; y++)
    for (gint x = 0; x < FT_NN_INPUT_WIDTH; x++)
      cropped[y * FT_NN_INPUT_WIDTH + x] = delta[(y + y0) * FT6652_FRAME_W + (x + x0)];

  median_filter_3x3 (cropped, filtered, FT_NN_INPUT_HEIGHT, FT_NN_INPUT_WIDTH);

  memcpy (sorted, filtered, sizeof (sorted));
  qsort (sorted, FT_NN_INPUT_SIZE, sizeof (gfloat), cmp_float);
  gfloat p5 = sorted[(gsize) (FT_NN_INPUT_SIZE * 0.05)];
  gfloat p95 = sorted[(gsize) (FT_NN_INPUT_SIZE * 0.95)];
  gfloat range = (p95 > p5) ? (p95 - p5) : 1.0f;

  for (gint i = 0; i < FT_NN_INPUT_SIZE; i++)
    {
      gfloat v = (filtered[i] - p5) / range;
      if (v < 0.0f) v = 0.0f;
      if (v > 1.0f) v = 1.0f;
      nn_out[i] = v;
    }
}

/* ---- Template serialization ---- */

static int
serialize_templates (const FtNNTemplate *templates,
                     int                 count,
                     uint8_t           **out_data,
                     size_t             *out_len)
{
  FtNNSerialHeader hdr = {
    .magic = FT_NN_SERIAL_MAGIC,
    .version = FT_NN_SERIAL_VERSION,
    .num_templates = count,
    .template_size = sizeof (FtNNTemplate),
  };
  size_t total = sizeof (hdr) + (size_t) count * sizeof (FtNNTemplate);
  uint8_t *data = g_malloc (total);

  memcpy (data, &hdr, sizeof (hdr));
  memcpy (data + sizeof (hdr), templates, (size_t) count * sizeof (FtNNTemplate));
  *out_data = data;
  *out_len = total;
  return 0;
}

static int
deserialize_templates (const uint8_t  *data,
                       size_t          len,
                       FtNNTemplate  **out_templates,
                       int            *out_count)
{
  FtNNSerialHeader hdr;

  if (len < sizeof (hdr))
    return -1;
  memcpy (&hdr, data, sizeof (hdr));

  if (hdr.magic != FT_NN_SERIAL_MAGIC ||
      hdr.version != FT_NN_SERIAL_VERSION ||
      hdr.template_size != sizeof (FtNNTemplate) ||
      hdr.num_templates == 0 ||
      len != sizeof (hdr) + (size_t) hdr.num_templates * sizeof (FtNNTemplate))
    return -1;

  *out_templates = g_malloc ((size_t) hdr.num_templates * sizeof (FtNNTemplate));
  memcpy (*out_templates, data + sizeof (hdr),
          (size_t) hdr.num_templates * sizeof (FtNNTemplate));
  *out_count = (int) hdr.num_templates;
  return 0;
}

/* ---- Polling & action state machine ---- */

static void
stop_polling (FpiDeviceFocaltech6652 *self)
{
  if (self->poll_timeout_id)
    {
      g_source_remove (self->poll_timeout_id);
      self->poll_timeout_id = 0;
    }
}

static void
handle_captured_frame (FpiDeviceFocaltech6652 *self, const gfloat *delta)
{
  FpDevice *dev = FP_DEVICE (self);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  gfloat nn_img[FT_NN_INPUT_SIZE];

  ft6652_to_nn_input (delta, nn_img);

  if (action == FPI_DEVICE_ACTION_ENROLL)
    {
      if (!ft_nn_check_quality (nn_img))
        {
          fpi_device_enroll_progress (dev, self->enroll_stage, NULL,
                                      fpi_device_retry_new (FP_DEVICE_RETRY_CENTER_FINGER));
          return;
        }

      FtNNTemplate *tmpl = &self->enroll_templates[self->enroll_count];
      if (!ft_nn_create_template (nn_img, tmpl))
        {
          fpi_device_enroll_progress (dev, self->enroll_stage, NULL,
                                      fpi_device_retry_new (FP_DEVICE_RETRY_GENERAL));
          return;
        }

      self->enroll_count++;
      self->enroll_stage++;

      FpPrint *enroll_template = NULL;
      fpi_device_get_enroll_data (dev, &enroll_template);

      if (self->enroll_stage >= NR_ENROLL_STAGES)
        {
          uint8_t *blob = NULL;
          size_t blob_len = 0;

          stop_polling (self);
          serialize_templates (self->enroll_templates, self->enroll_count, &blob, &blob_len);

          FpPrint *print = fp_print_new (dev);
          fpi_print_set_type (print, FPI_PRINT_RAW);
          fpi_print_set_device_stored (print, FALSE);

          g_object_set (print,
                        "finger", fp_print_get_finger (enroll_template),
                        "username", fp_print_get_username (enroll_template),
                        "description", fp_print_get_description (enroll_template),
                        NULL);

          GVariant *data = g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, blob, blob_len, 1);
          g_object_set (print, "fpi-data", data, NULL);
          g_free (blob);

          g_clear_pointer (&self->enroll_templates, g_free);
          self->enroll_count = 0;
          self->enroll_stage = 0;

          fpi_device_enroll_complete (dev, print, NULL);
        }
      else
        {
          fpi_device_enroll_progress (dev, self->enroll_stage, NULL, NULL);
        }
    }
  else if (action == FPI_DEVICE_ACTION_VERIFY)
    {
      FtNNMatchResult result = { 0 };
      FpPrint *verify_print = NULL;

      if (!ft_nn_check_quality (nn_img))
        {
          g_warning ("FT6652 verify: low quality frame, requesting retry");
          fpi_device_verify_report (dev, FPI_MATCH_ERROR, NULL,
                                    fpi_device_retry_new (FP_DEVICE_RETRY_CENTER_FINGER));
          return;
        }

      fpi_device_get_verify_data (dev, &verify_print);
      stop_polling (self);

      gboolean ok = ft_nn_verify (&self->match_ctx, nn_img,
                                  self->verify_templates, self->verify_count, &result) &&
                    result.matched;
      g_warning ("FT6652 verify: matched=%d dist=%.4f agreeing=%d/%d tta=%d/%d ncc=%.3f ori_diff=%.1f",
                 ok, result.best_distance, result.templates_below_threshold,
                 self->verify_count, result.tta_votes, result.tta_total,
                 result.best_ncc, result.min_orientation_diff);

      if (ok)
        {
          fpi_device_verify_report (dev, FPI_MATCH_SUCCESS, verify_print, NULL);
        }
      else
        {
          fpi_device_verify_report (dev, FPI_MATCH_FAIL, NULL, NULL);
        }

      g_clear_pointer (&self->verify_templates, g_free);
      self->verify_count = 0;
      fpi_device_verify_complete (dev, NULL);
    }
  else if (action == FPI_DEVICE_ACTION_IDENTIFY)
    {
      GPtrArray *prints = NULL;
      FpPrint *matched_print = NULL;

      if (!ft_nn_check_quality (nn_img))
        {
          g_warning ("FT6652 identify: low quality frame, requesting retry");
          fpi_device_identify_report (dev, NULL, NULL,
                                      fpi_device_retry_new (FP_DEVICE_RETRY_CENTER_FINGER));
          return;
        }

      fpi_device_get_identify_data (dev, &prints);
      stop_polling (self);

      if (prints != NULL)
        {
          for (guint i = 0; i < prints->len; i++)
            {
              FpPrint *p = g_ptr_array_index (prints, i);
              g_autoptr(GVariant) data = NULL;
              g_autofree FtNNTemplate *templates = NULL;
              int count = 0;
              gsize raw_len = 0;
              const uint8_t *raw = NULL;
              FtNNMatchResult result = { 0 };

              g_object_get (p, "fpi-data", &data, NULL);
              if (data == NULL)
                continue;
              raw = g_variant_get_fixed_array (data, &raw_len, 1);
              if (deserialize_templates (raw, raw_len, &templates, &count) != 0)
                continue;

              gboolean ok = ft_nn_verify (&self->match_ctx, nn_img, templates, count, &result) &&
                            result.matched;
              g_warning ("FT6652 identify[%u]: matched=%d dist=%.4f agreeing=%d/%d tta=%d/%d ncc=%.3f ori_diff=%.1f",
                         i, ok, result.best_distance, result.templates_below_threshold,
                         count, result.tta_votes, result.tta_total,
                         result.best_ncc, result.min_orientation_diff);
              if (ok)
                {
                  matched_print = p;
                  break;
                }
            }
        }

      fpi_device_identify_report (dev, matched_print, NULL, NULL);
      fpi_device_identify_complete (dev, NULL);
    }
}

static gboolean
poll_timeout_cb (gpointer user_data)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (user_data);
  FpDevice *dev = FP_DEVICE (self);
  g_autoptr(GError) error = NULL;
  g_autofree guint16 *pixels = g_malloc (FT6652_FRAME_PIXELS * sizeof (guint16));
  g_autofree gfloat *delta = g_malloc (FT6652_FRAME_PIXELS * sizeof (gfloat));

  if (self->deactivating)
    {
      self->poll_timeout_id = 0;
      return G_SOURCE_REMOVE;
    }

  if (!ft6652_capture_frame (dev, pixels, &error))
    {
      fp_warn ("FT6652 capture error: %s", error->message);
      return G_SOURCE_CONTINUE;
    }

  gboolean touched = ft6652_measure_touch (self, pixels, delta);
  if (touched && !self->finger_on_sensor)
    {
      self->finger_on_sensor = TRUE;
      fpi_device_report_finger_status (dev, FP_FINGER_STATUS_PRESENT);

      /* Wait 150ms for finger to settle flat on sensor and capture a crisp frame */
      g_usleep (150000);
      if (ft6652_capture_frame (dev, pixels, &error) &&
          ft6652_measure_touch (self, pixels, delta))
        {
          handle_captured_frame (self, delta);
        }
      else
        {
          g_clear_error (&error);
          self->finger_on_sensor = FALSE;
          fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NONE);
        }

      if (self->poll_timeout_id == 0)
        return G_SOURCE_REMOVE;
    }
  else if (!touched && self->finger_on_sensor)
    {
      self->finger_on_sensor = FALSE;
      fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NONE);
    }

  return G_SOURCE_CONTINUE;
}

static void
start_polling (FpiDeviceFocaltech6652 *self)
{
  stop_polling (self);
  self->deactivating = FALSE;
  self->finger_on_sensor = FALSE;
  self->poll_timeout_id = g_timeout_add (FT6652_POLL_MS, poll_timeout_cb, self);
}

/* ---- FpDevice vfuncs ---- */

static void
dev_open (FpDevice *dev)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (dev);
  g_autoptr(GError) error = NULL;

  if (!g_usb_device_claim_interface (fpi_device_get_usb_device (dev), 0, 0, &error))
    {
      fpi_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }

  if (!ft6652_init_sensor (dev, &error))
    {
      fpi_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }

  ft_nn_match_init (&self->match_ctx);
  fpi_device_open_complete (dev, NULL);
}

static void
dev_close (FpDevice *dev)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (dev);
  g_autoptr(GError) error = NULL;

  stop_polling (self);
  g_clear_pointer (&self->enroll_templates, g_free);
  g_clear_pointer (&self->verify_templates, g_free);
  g_usb_device_release_interface (fpi_device_get_usb_device (dev), 0, 0, &error);
  fpi_device_close_complete (dev, g_steal_pointer (&error));
}

static void
dev_enroll (FpDevice *dev)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (dev);
  g_autoptr(GError) error = NULL;

  if (!self->has_baseline && !ft6652_calibrate_fpn (self, &error))
    {
      fpi_device_enroll_complete (dev, NULL, g_steal_pointer (&error));
      return;
    }

  g_clear_pointer (&self->enroll_templates, g_free);
  self->enroll_templates = g_malloc0 (NR_ENROLL_STAGES * sizeof (FtNNTemplate));
  self->enroll_count = 0;
  self->enroll_stage = 0;
  start_polling (self);
}

static void
dev_verify (FpDevice *dev)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (dev);
  FpPrint *print = NULL;
  g_autoptr(GVariant) data = NULL;
  g_autoptr(GError) error = NULL;
  const uint8_t *raw = NULL;
  gsize raw_len = 0;

  fpi_device_get_verify_data (dev, &print);
  g_object_get (print, "fpi-data", &data, NULL);
  if (data == NULL)
    {
      fpi_device_verify_complete (dev, fpi_device_error_new (FP_DEVICE_ERROR_DATA_INVALID));
      return;
    }

  raw = g_variant_get_fixed_array (data, &raw_len, 1);
  g_clear_pointer (&self->verify_templates, g_free);
  if (deserialize_templates (raw, raw_len, &self->verify_templates, &self->verify_count) != 0)
    {
      fpi_device_verify_complete (dev, fpi_device_error_new (FP_DEVICE_ERROR_DATA_INVALID));
      return;
    }

  if (!self->has_baseline && !ft6652_calibrate_fpn (self, &error))
    {
      g_clear_pointer (&self->verify_templates, g_free);
      self->verify_count = 0;
      fpi_device_verify_complete (dev, g_steal_pointer (&error));
      return;
    }

  start_polling (self);
}

static void
dev_identify (FpDevice *dev)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (dev);
  g_autoptr(GError) error = NULL;

  if (!self->has_baseline && !ft6652_calibrate_fpn (self, &error))
    {
      fpi_device_identify_complete (dev, g_steal_pointer (&error));
      return;
    }

  start_polling (self);
}

static void
dev_cancel (FpDevice *dev)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (dev);
  FpiDeviceAction action = fpi_device_get_current_action (dev);

  self->deactivating = TRUE;
  stop_polling (self);

  if (action == FPI_DEVICE_ACTION_ENROLL)
    {
      g_clear_pointer (&self->enroll_templates, g_free);
      self->enroll_count = 0;
      self->enroll_stage = 0;
      fpi_device_enroll_complete (dev, NULL,
                                  fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
    }
  else if (action == FPI_DEVICE_ACTION_VERIFY)
    {
      g_clear_pointer (&self->verify_templates, g_free);
      self->verify_count = 0;
      fpi_device_verify_complete (dev,
                                  fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
    }
  else if (action == FPI_DEVICE_ACTION_IDENTIFY)
    {
      fpi_device_identify_complete (dev,
                                    fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
    }
}

static const FpIdEntry id_table[] = {
  { .vid = FT6652_VID, .pid = FT6652_PID },
  { .vid = 0, .pid = 0 },
};

static void
fpi_device_focaltech6652_init (FpiDeviceFocaltech6652 *self)
{
  self->has_baseline = FALSE;
  self->poll_timeout_id = 0;
  self->enroll_templates = NULL;
  self->verify_templates = NULL;
}

static void
fpi_device_focaltech6652_finalize (GObject *object)
{
  FpiDeviceFocaltech6652 *self = FPI_DEVICE_FOCALTECH6652 (object);

  stop_polling (self);
  g_clear_pointer (&self->enroll_templates, g_free);
  g_clear_pointer (&self->verify_templates, g_free);

  G_OBJECT_CLASS (fpi_device_focaltech6652_parent_class)->finalize (object);
}

static void
fpi_device_focaltech6652_class_init (FpiDeviceFocaltech6652Class *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = fpi_device_focaltech6652_finalize;

  dev_class->id = "focaltech6652";
  dev_class->full_name = "FocalTech FT9362 (2808:6652) Fingerprint Reader";
  dev_class->type = FP_DEVICE_TYPE_USB;
  dev_class->id_table = id_table;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
  dev_class->nr_enroll_stages = NR_ENROLL_STAGES;
  dev_class->temp_hot_seconds = -1;
  dev_class->features = FP_DEVICE_FEATURE_VERIFY |
                        FP_DEVICE_FEATURE_IDENTIFY;

  dev_class->open = dev_open;
  dev_class->close = dev_close;
  dev_class->enroll = dev_enroll;
  dev_class->verify = dev_verify;
  dev_class->identify = dev_identify;
  dev_class->cancel = dev_cancel;
}
