/* See ls_imu.h. Register map from the InvenSense ICM-20948 datasheet
   (DS-000189 v1.3) and the AK09916 datasheet, not from memory. */
#include "ls_imu.h"
#include "ls_imu_pose_policy.h"
#include "ls_imu_heading_math.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "ls_pins.h"

#include "ls_i2c.h"

static const char *TAG = "ls_imu";

#if LS_HAS_IMU

static SemaphoreHandle_t s_sample_lock;
static StaticSemaphore_t s_sample_lock_storage;

/* THE ICM20948 HAS BANKED REGISTERS, and that is the one thing about
   this part that catches people out. Register 0x7F is the bank select and it
   is the SAME register in all four banks - everything else means a different
   thing depending on which bank is current. A driver that forgets a bank
   switch does not fail, it reads a plausible number from the wrong place. */
#define REG_BANK_SEL     0x7F

/* Bank 0 */
#define B0_WHO_AM_I      0x00
#define B0_USER_CTRL     0x03
#define B0_PWR_MGMT_1    0x06
#define B0_PWR_MGMT_2    0x07
#define B0_INT_PIN_CFG   0x0F
#define B0_ACCEL_XOUT_H  0x2D    /* 6 accel, 6 gyro, 2 temp, contiguous */

/* Bank 2 */
#define B2_GYRO_SMPLRT   0x00
#define B2_GYRO_CONFIG_1 0x01
#define B2_ACCEL_CFG     0x14
#define B2_ACCEL_SMPLRT_H 0x10
#define B2_ACCEL_SMPLRT_L 0x11

#define WHO_AM_I_ICM20948 0xEA

/* PWR_MGMT_1 */
#define PWR1_DEVICE_RESET 0x80
#define PWR1_SLEEP        0x40
#define PWR1_CLK_AUTO     0x01

/* USER_CTRL */
#define USER_I2C_MST_EN   0x20

/* INT_PIN_CFG */
#define INTPIN_BYPASS_EN  0x02

/* The magnetometer, once bypass has exposed it.

   AK09916 in the ICM's package. Its address is fixed at 0x0C and it is only
   reachable while the ICM's own I2C master is off and BYPASS_EN is set. */
#define MAG_ADDR         0x0C
#define MAG_WIA2         0x01    /* device id, reads 0x09 */
#define MAG_ST1          0x10
#define MAG_HXL          0x11
#define MAG_ST2          0x18
#define MAG_CNTL2        0x31
#define MAG_CNTL3        0x32

#define MAG_WIA2_AK09916 0x09
#define MAG_MODE_100HZ   0x08
#define MAG_SRST         0x01

/* Full-scale defaults after reset: accel +-2 g, gyro +-250 dps. Both are the
   right choice here - orientation and a slow heading, not a crash recorder -
   so the sensitivity constants below are the datasheet's for those ranges. */
#define ACCEL_LSB_PER_G   16384.0f
#define GYRO_LSB_PER_DPS    131.0f
/* The AK09916 is fixed at 0.15 uT per count. */
#define MAG_UT_PER_LSB       0.15f

/* The bus is shared with the touch controller, which is polled at 10 ms and
   matters more. Fifty milliseconds is twenty reads a second, which is far
   more than a screen rotation or a compass needle needs. */
#define CACHE_US  50000
#define MAG_HOLD_US 250000
#define MAG_RETRY_US 1000000

static i2c_master_dev_handle_t s_dev;
static i2c_master_dev_handle_t s_mag;
static bool s_present;
static bool s_mag_present;
#if defined(LS_BOARD_IMU_LSM6DS3_ADDR)
static bool s_lsm;                     /* the fitted six-axis sensor answers */
#endif
static uint8_t s_bank = 0xFF;          /* unknown until the first select */

static ls_imu_sample_t s_cache;
static int64_t         s_cache_us;
static int64_t         s_mag_us, s_mag_retry_us;

/* ------------------------------------------------------------------- bus -- */

static bool wr(uint8_t reg, uint8_t val)
{
    if (!s_dev) return false;
    const uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 100) == ESP_OK;
}

static bool rd(uint8_t reg, uint8_t *out, size_t n)
{
    if (!s_dev) return false;
    return i2c_master_transmit_receive(s_dev, &reg, 1, out, n, 100) == ESP_OK;
}

static bool checked_wr(uint8_t reg, uint8_t value)
{
    uint8_t actual;
    return wr(reg, value) && rd(reg, &actual, 1) && actual == value;
}

static bool bank(uint8_t n)
{
    if (s_bank == n) return true;
    /* The bank number sits in bits 5:4, not in the low bits. Writing the
       plain number selects bank 0 every time and every read after it comes
       from the wrong place while looking entirely reasonable. */
    if (!wr(REG_BANK_SEL, (uint8_t)(n << 4))) return false;
    s_bank = n;
    return true;
}

static bool mag_wr(uint8_t reg, uint8_t val)
{
    if (!s_mag) return false;
    const uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_mag, buf, sizeof(buf), 100) == ESP_OK;
}

static bool mag_rd(uint8_t reg, uint8_t *out, size_t n)
{
    if (!s_mag) return false;
    return i2c_master_transmit_receive(s_mag, &reg, 1, out, n, 100) == ESP_OK;
}

/* ------------------------------------------------------------------ init -- */

static void mag_start(void)
{
    /* Bypass first, or 0x0C is not on this bus at all.

       The ICM's own I2C master has to be off before the aux bus can be
       shorted onto the main one, and both bits live in bank 0. Doing this in
       the wrong order leaves the magnetometer invisible and looks exactly
       like a part that is not fitted. */
    if (!bank(0)) return;
    uint8_t uc = 0;
    if (rd(B0_USER_CTRL, &uc, 1))
        wr(B0_USER_CTRL, (uint8_t)(uc & ~USER_I2C_MST_EN));
    wr(B0_INT_PIN_CFG, INTPIN_BYPASS_EN);
    vTaskDelay(pdMS_TO_TICKS(10));

    if (ls_i2c_device(LS_I2C_SECONDARY, MAG_ADDR, 100 * 1000, &s_mag) != ESP_OK)
        return;

    uint8_t id = 0;
    if (!mag_rd(MAG_WIA2, &id, 1) || id != MAG_WIA2_AK09916) {
        ESP_LOGW(TAG, "no AK09916 behind the IMU (id 0x%02X) - accelerometer "
                      "and gyroscope only", id);
        i2c_master_bus_rm_device(s_mag);
        s_mag = NULL;
        return;
    }

    mag_wr(MAG_CNTL3, MAG_SRST);
    vTaskDelay(pdMS_TO_TICKS(10));
    mag_wr(MAG_CNTL2, MAG_MODE_100HZ);
    s_mag_present = true;
    ESP_LOGI(TAG, "AK09916 magnetometer up at 0x%02X", MAG_ADDR);
}

static esp_err_t icm_start(void)
{
    esp_err_t err = ls_i2c_device(LS_I2C_SECONDARY, ls_pins_imu_addr(),
                                  100 * 1000, &s_dev);
    if (err != ESP_OK) return err;

    s_bank = 0xFF;
    if (!bank(0)) return ESP_ERR_INVALID_STATE;

    uint8_t who = 0;
    if (!rd(B0_WHO_AM_I, &who, 1)) {
        ESP_LOGW(TAG, "no ACK at 0x%02X", ls_pins_imu_addr());
        return ESP_ERR_NOT_FOUND;
    }
    if (who != WHO_AM_I_ICM20948) {
        /* Something answers, and it is not this part. Say what it said: an
           address is not a part number, and guessing is what put two
           addresses in the handoff notes that were never there. */
        ESP_LOGW(TAG, "0x%02X answered 0x%02X, expected 0x%02X for an ICM20948",
                 ls_pins_imu_addr(), who, WHO_AM_I_ICM20948);
        return ESP_ERR_NOT_FOUND;
    }

    /* Reset, then wake. The datasheet asks for 100 ms after a device reset
       and the part answers its address long before it is ready to be
       configured, so this delay is not optional. */
    if (!wr(B0_PWR_MGMT_1, PWR1_DEVICE_RESET)) return ESP_ERR_INVALID_STATE;
    vTaskDelay(pdMS_TO_TICKS(100));
    s_bank = 0xFF;
    if (!bank(0)) return ESP_ERR_INVALID_STATE;

    if (!checked_wr(B0_PWR_MGMT_1, PWR1_CLK_AUTO)) return ESP_ERR_INVALID_STATE;
    vTaskDelay(pdMS_TO_TICKS(10));
    /* DS-000189 tables 16/18: 1125/11 = 102.27 Hz, +/-250 dps,
       gyro DLPF 6: 5.7 Hz (8.9 Hz noise BW); accel DLPF 6: 5.7 Hz.
       The former 196.6 Hz filter aliased into our 20 Hz consumer. Never
       claim the scale is configured if a write/readback failed. */
    if (!checked_wr(B0_PWR_MGMT_2, 0x00) || !bank(2) ||
        !checked_wr(B2_GYRO_SMPLRT, 10) ||
        !checked_wr(B2_GYRO_CONFIG_1, 0x31) ||
        !checked_wr(B2_ACCEL_SMPLRT_H, 0) ||
        !checked_wr(B2_ACCEL_SMPLRT_L, 10) ||
        !checked_wr(B2_ACCEL_CFG, 0x31) || !bank(0))
        return ESP_ERR_INVALID_STATE;

    s_present = true;
    ESP_LOGI(TAG, "ICM20948 verified at 0x%02X: 102.27 Hz, +/-250 dps, +/-2 g, 5.7 Hz LPF", ls_pins_imu_addr());

    mag_start();

    /* Let the first samples exist before anybody asks for one. */

    vTaskDelay(pdMS_TO_TICKS(60));
    ls_imu_read(NULL);
    s_cache_us = 0;          /* that sample was the warm-up, not a reading */
    return ESP_OK;
}

#if defined(LS_BOARD_IMU_LSM6DS3_ADDR)
/* LSM6DS3TR-C (DocID030071): accelerometer and gyroscope, no magnetometer.
   Little endian, and one register map. */
#define LSM_WHO_AM_I    0x0F
#define LSM_WHO_VALUE   0x6A
#define LSM_CTRL1_XL    0x10    /* 0x50: 208 Hz, +/-2 g */
#define LSM_CTRL2_G     0x11    /* 0x50: 208 Hz, +/-245 dps */
#define LSM_CTRL3_C     0x12    /* 0x44: whole samples, address counts up */
#define LSM_CTRL8_XL    0x17    /* 0xC0: low pass at a ninth of the rate */
#define LSM_OUT_TEMP_L  0x20    /* temp, gyro xyz, accel xyz: 14 bytes */
#define LSM_G_PER_LSB   0.000061f
#define LSM_DPS_PER_LSB 0.00875f

static esp_err_t lsm_start(void)
{
    /* The touch chip shares this bus: 400 kHz keeps a reading under 0.5 ms. */
    esp_err_t err = ls_i2c_device(LS_I2C_PRIMARY, LS_BOARD_IMU_LSM6DS3_ADDR, 400 * 1000, &s_dev);
    if (err != ESP_OK) return err;
    uint8_t who = 0;
    if (!rd(LSM_WHO_AM_I, &who, 1) || who != LSM_WHO_VALUE) {
        ESP_LOGW(TAG, "no LSM6DS3TR-C at 0x%02X (id 0x%02X)", LS_BOARD_IMU_LSM6DS3_ADDR, who);
        err = ESP_ERR_NOT_FOUND;
    } else if (!wr(LSM_CTRL3_C, 0x01)) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        vTaskDelay(pdMS_TO_TICKS(10));                   /* its software reset */
        if (!checked_wr(LSM_CTRL3_C, 0x44) || !checked_wr(LSM_CTRL1_XL, 0x50) ||
            !checked_wr(LSM_CTRL2_G, 0x50) || !checked_wr(LSM_CTRL8_XL, 0xC0))
            err = ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return err;
    }
    s_lsm = s_present = true;
    ESP_LOGI(TAG, "LSM6DS3TR-C at 0x%02X: 208 Hz, +/-2 g, +/-245 dps", LS_BOARD_IMU_LSM6DS3_ADDR);
    return ESP_OK;
}

static int16_t le16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

static bool lsm_sample(ls_imu_sample_t *s)
{
    uint8_t b[14];
    if (!rd(LSM_OUT_TEMP_L, b, sizeof(b))) return false;
    memset(s, 0, sizeof(*s));
    s->temp_c = (float)le16(b) / 256.0f + 25.0f;
    /* Screen axes from the chip's, as M5Unified has them for this board. */
    s->gx = -(float)le16(b + 4) * LSM_DPS_PER_LSB;
    s->gy = -(float)le16(b + 2) * LSM_DPS_PER_LSB;
    s->gz = -(float)le16(b + 6) * LSM_DPS_PER_LSB;
    s->ax = -(float)le16(b + 10) * LSM_G_PER_LSB;
    s->ay = -(float)le16(b + 8) * LSM_G_PER_LSB;
    s->az = -(float)le16(b + 12) * LSM_G_PER_LSB;
    return true;
}
#endif

esp_err_t ls_imu_start(void)
{
    if (!s_sample_lock) s_sample_lock = xSemaphoreCreateMutexStatic(&s_sample_lock_storage);
    if (s_present) return ESP_OK;
#if defined(LS_BOARD_IMU_LSM6DS3_ADDR)
    /* An add-on nine-axis sensor brings a compass, so it goes first. */
    if (ls_i2c_probe(LS_I2C_SECONDARY, ls_pins_imu_addr(), 50) == ESP_OK && icm_start() == ESP_OK)
        return ESP_OK;
    if (s_dev) { i2c_master_bus_rm_device(s_dev); s_dev = NULL; }
    return lsm_start();
#else
    return icm_start();
#endif
}

bool ls_imu_present(void) { return s_present; }
#if defined(LS_BOARD_IMU_LSM6DS3_ADDR)
bool ls_imu_has_compass(void) { return !s_lsm; }
#else
bool ls_imu_has_compass(void) { return true; }
#endif

/* ------------------------------------------------------------------ read -- */

static void mount_xy(float x, float y, float *sx, float *sy)
{
#if LS_BOARD_IMU_MOUNT_DEG == 90
    *sx = -y; *sy =  x;
#elif LS_BOARD_IMU_MOUNT_DEG == 180
    *sx = -x; *sy = -y;
#elif LS_BOARD_IMU_MOUNT_DEG == 270
    *sx =  y; *sy = -x;
#else
    *sx =  x; *sy =  y;
#endif
}

static int16_t be16(const uint8_t *p) { return (int16_t)((p[0] << 8) | p[1]); }

static bool sample_locked(ls_imu_sample_t *out)
{
    if (!s_present) return false;

    const int64_t now = esp_timer_get_time();
    int64_t keep = CACHE_US;
#if defined(LS_BOARD_IMU_LSM6DS3_ADDR)
    if (s_lsm) keep = 15000;
#endif
    if (s_cache_us && (now - s_cache_us) < keep) {
        if (out) *out = s_cache;
        return true;
    }

#if defined(LS_BOARD_IMU_LSM6DS3_ADDR)
    if (s_lsm) {
        ls_imu_sample_t l;
        if (!lsm_sample(&l)) return false;
        s_cache = l;
        s_cache_us = now;
        if (out) *out = l;
        return true;
    }
#endif

    if (!bank(0)) return false;
    uint8_t b[14];
    if (!rd(B0_ACCEL_XOUT_H, b, sizeof(b))) return false;

    /* Turned into SCREEN axes on the way out, once, here.

       This applies to acceleration and gyro. Magnetic samples retain their
       existing calibration basis; see ls_imu_heading_math.h. */
    ls_imu_sample_t s;
    memset(&s, 0, sizeof(s));
    mount_xy((float)be16(b + 0) / ACCEL_LSB_PER_G,
             (float)be16(b + 2) / ACCEL_LSB_PER_G, &s.ax, &s.ay);
    s.az = (float)be16(b + 4) / ACCEL_LSB_PER_G;
    mount_xy((float)be16(b + 6)  / GYRO_LSB_PER_DPS,
             (float)be16(b + 8)  / GYRO_LSB_PER_DPS, &s.gx, &s.gy);
    s.gz = (float)be16(b + 10) / GYRO_LSB_PER_DPS;
    /* Datasheet: degrees C = (raw / 333.87) + 21. */
    s.temp_c = ((float)be16(b + 12) / 333.87f) + 21.0f;

    if (s_mag_present) {
        uint8_t st1 = 0;
        if (mag_rd(MAG_ST1, &st1, 1) && (st1 & 0x01)) {
            uint8_t m[8];
            /* Six data bytes AND ST2, in one read.

               ST2 is the measurement-complete register and reading it is what
               releases the AK09916 to take the next sample. A driver that
               reads only the data gets one reading and then the same reading
               for ever, which looks like a compass that has frozen rather
               than like a missing register read. */
            if (mag_rd(MAG_HXL, m, sizeof(m))) {
                /* The magnetometer is little endian where the ICM is big -
                   they are different silicon in one package. */
                const int16_t hx = (int16_t)(m[0] | (m[1] << 8));
                const int16_t hy = (int16_t)(m[2] | (m[3] << 8));
                const int16_t hz = (int16_t)(m[4] | (m[5] << 8));
                const uint8_t st2 = m[7];
                /* Bit 3 is the overflow flag; the sample is meaningless. */
                if (!(st2 & 0x08)) {

                    mount_xy((float)hy * MAG_UT_PER_LSB,
                             (float)hx * MAG_UT_PER_LSB, &s.mx, &s.my);
                    s.mz = (float)-hz * MAG_UT_PER_LSB;
                    s.mag_valid = true;
                    s_mag_us = now;
                }
            }
        }
        if (!s.mag_valid && s_mag_us && now - s_mag_us <= MAG_HOLD_US) {
            s.mx = s_cache.mx; s.my = s_cache.my; s.mz = s_cache.mz;
            s.mag_valid = s_cache.mag_valid;
        }
        if (!s.mag_valid && now - s_mag_retry_us >= MAG_RETRY_US) {
            s_mag_retry_us = now;
            ESP_LOGW(TAG, "AK09916 stalled; restarting conversions");
            mag_wr(MAG_CNTL3, MAG_SRST);
            vTaskDelay(pdMS_TO_TICKS(10));
            mag_wr(MAG_CNTL2, MAG_MODE_100HZ);
        }
    }

    s_cache = s;
    s_cache_us = now;
    if (out) *out = s;
    return true;
}

/* ------------------------------------------------------------------ pose -- */

/* Hysteresis, and why the numbers are what they are. */

/* Half a second was the shipped response and is already long enough to
   reject an accidental tilt.  The field-app integration raised this to
   900 ms, which made every deliberate turn visibly lag. */
#ifdef LS_BOARD_POSE_HOLD_MS
#define POSE_HOLD_US (LS_BOARD_POSE_HOLD_MS * 1000)
#else
#define POSE_HOLD_US 500000
#endif
#ifdef LS_BOARD_POSE_MAX_DPS
#define POSE_MAX_DPS LS_BOARD_POSE_MAX_DPS
#else
#define POSE_MAX_DPS 60
#endif

static ls_imu_pose_t s_pose = LS_IMU_FLAT;
static ls_imu_pose_t s_pose_pending = LS_IMU_FLAT;
static int64_t       s_pose_since;

static ls_imu_pose_t pose_of(const ls_imu_sample_t *s)
{
    return ls_imu_classify_pose_at(s, POSE_MAX_DPS);
}

bool ls_imu_read(ls_imu_sample_t *out)
{
    if (!s_sample_lock || xSemaphoreTake(s_sample_lock, 0) != pdTRUE) return false;
    bool ok = sample_locked(out);
    xSemaphoreGive(s_sample_lock);
    return ok;
}

ls_imu_pose_t ls_imu_pose(void)
{
    ls_imu_sample_t s;
    if (!ls_imu_read(&s)) {
        /* The field logger and UI share this sensor.  Missing one nonblocking
           lock attempt is not evidence that the device changed pose, so do
           not restart an otherwise stable half-second decision. */
        return s_pose;
    }

    const ls_imu_pose_t now_pose = pose_of(&s);
    const int64_t now = esp_timer_get_time();

    /* FLAT is never adopted. It is the absence of an answer, not an answer,
       and adopting it would mean a screen laid flat on a bench forgets which
       way it was being read a moment ago. */
    if (now_pose == LS_IMU_FLAT) {
        s_pose_pending = s_pose;
        s_pose_since = now;
        return s_pose;
    }
    if (now_pose != s_pose_pending) {
        s_pose_pending = now_pose;
        s_pose_since = now;
        return s_pose;
    }
    if (now_pose != s_pose && (now - s_pose_since) >= POSE_HOLD_US)
        s_pose = now_pose;
    return s_pose;
}

float ls_imu_heading(void)
{
    ls_imu_sample_t s;
    if (!ls_imu_read(&s) || !s.mag_valid) return -1.0f;

    /* Flat-earth heading off X and Y. Tilt compensation needs the gravity
       vector folded in and is worth doing when something asks for a heading
       while the board is not level; saying so in the header is honest, and
       inventing the correction here would not be. */
    float deg = ls_imu_magnetic_heading(s.mx, s.my);
    return isfinite(deg) ? deg : -1.0f;
}

#else  /* !LS_HAS_IMU */

esp_err_t ls_imu_start(void) { return ESP_ERR_NOT_SUPPORTED; }
bool ls_imu_present(void) { return false; }
bool ls_imu_has_compass(void) { return true; }     /* as where no sensor answers */
bool ls_imu_read(ls_imu_sample_t *out) { (void)out; return false; }
ls_imu_pose_t ls_imu_pose(void) { return LS_IMU_FLAT; }
float ls_imu_heading(void) { return -1.0f; }

#endif /* LS_HAS_IMU */
