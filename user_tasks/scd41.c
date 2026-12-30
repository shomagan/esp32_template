/**
 * @file scd41.c
 * @brief Implementation of SCD41 sensor task and driver.
 */

#ifndef SCD41_C
#define SCD41_C 1

#include "type_def.h"
#include "main_config.h"
#include "regs.h"
#include "common.h"
#include "pin_map.h"
#include "sleep_control.h"
#include "regs_description.h"
#include "mirror_storage.h"
#include "driver/i2c.h"
#include "scd41.h"
#include "telegram.h"
#include "wireless_control.h"
#include "link_functions.h"

#define SCD41_TASK_PERIOD_MS 20000u
#define SCD41_I2C_ADDRESS 0x62
#define SCD41_CMD_MEASURE_SINGLE_SHOT 0x219D
#define SCD41_CMD_STOP_PERIODIC_MEASUREMENT 0x3F86
#define SCD41_SINGLE_SHOT_TIME_MS 5100u
#define SCD41_CMD_READ_MEASUREMENT 0xEC05
#define SLEEP_IS_ACTIVE ENABLE_DEEP_SLEEP
#define MIN_WORK_TIME_MINUTE 2

static const char *TAG = "scd41";
task_handle_t scd41_task_handle = NULL;
static const u32 def_table_version = 0x0001;

/*#generator_use_description {"user_task_regs":"start_struct"}*/
static scd41_reg_t scd41_reg_storage = {{0}};
scd41_reg_t * const scd41_reg = &scd41_reg_storage;
#define NUM_OF_SCD41_REG_VARS 8
static u8 scd41_reg_saved_buf[110];
static const char scd41_reg_space_name[] = "scd41_reg_t";
static regs_description_t const regs_description_scd41_reg[NUM_OF_SCD41_REG_VARS] = {
   { NULL, NULL, NULL, (u8*)&scd41_reg->vars.scd41_co2_level, 0,"CO2 level in ppm","scd41_co2_level", 0x14016000, 0x312c0, U16_REGS_FLAG, 1, 3, 11 },//!< "CO2 level in ppm" &ro
   { NULL, NULL, NULL, (u8*)&scd41_reg->vars.scd41_temperature, 0,"Temperature in Celsius","scd41_temperature", 0x14016001, 0x312c1, FLOAT_REGS_FLAG, 1, 3, 11 },//!< "Temperature in Celsius" &ro
   { NULL, NULL, NULL, (u8*)&scd41_reg->vars.scd41_humidity, 0,"Humidity in percentage","scd41_humidity", 0x14016002, 0x312c3, FLOAT_REGS_FLAG, 1, 3, 11 },//!< "Humidity in percentage" &ro
   { NULL, NULL, NULL, (u8*)&scd41_reg->vars.scd41_settings, 0,"Settings for SCD41 sensor","scd41_settings", 0x14016003, 0x312c5, U16_REGS_FLAG, 1, 5, 11 },//!< "Settings for SCD41 sensor" &save
   { &def_scd41_measur_interval, &def_min_scd41_measur_interval, &def_max_scd41_measur_interval, (u8*)&scd41_reg->vars.scd41_measur_interval, 2,"minutes between a measurement","scd41_measur_interval", 0x14016004, 0x312c6, U16_REGS_FLAG, 1, 197, 11 },//!< "minutes between a measurement" &save &def &min &max
   { NULL, NULL, NULL, (u8*)&scd41_reg->vars.scd41_index_in_array, 4,"Index in array","scd41_index_in_array", 0x14016005, 0x312c7, U16_REGS_FLAG, 1, 7, 11 },//!< "Index in array" &ro &save
   { NULL, NULL, NULL, (u8*)&scd41_reg->vars.scd41_co2_array[0], 6,"CO2 level in ppm","scd41_co2_array", 0x14016006, 0x312c8, U16_REGS_FLAG, 48, 7, 11 },//!< "CO2 level in ppm" &ro &save
   { &def_table_version, NULL, NULL, (u8*)&scd41_reg->vars.table_version, 102,"table version, resets regs to defaults on mismatch","table_version", 0x14016007, 0x312f8, U32_REGS_FLAG, 1, 7, 11 },//!< "table version, resets regs to defaults on mismatch" &ro &save &def
};
const regs_description_list_t regs_table_scd41_reg = {
   .description = regs_description_scd41_reg,
   .num_of_regs = NUM_OF_SCD41_REG_VARS,
   .table_version = &def_table_version,
   .space_name = scd41_reg_space_name,
   .saved_regs_buffer = scd41_reg_saved_buf,
   .saved_regs_buffer_size = sizeof(scd41_reg_saved_buf),
};
/*#generator_use_description {"user_task_regs":"end_struct"}*/

/* Default values for scd41_measur_interval (used in regs_description_user.c) */
const u16 def_scd41_measur_interval     = 60u;    /* minutes */
const u16 def_min_scd41_measur_interval = 5u;     /* minutes */
const u16 def_max_scd41_measur_interval = 1440u;  /* 1 day in minutes */

static int scd41_task_init(void);
static int scd41_task_deinit(void);
static int handle_sleeping(u32 minutes_of_the_day);
static esp_err_t scd41_driver_init(void);
static esp_err_t scd41_send_command(u16 command);
static esp_err_t scd41_read_measurement(uint16_t *co2_ppm, float *humidity, float *temperature);
static int handle_scd_data(uint16_t co2_level, float humidity, float temperature, u8 *co2_level_captured);
static int store_array_of_co2_levels(uint16_t co2_level);
static int scd41_task_init(void){
   int result = 0;
   regs_global->vars.current_state[0] |= CS0_TASK_ACTIVE_SCD41;
   int table_ind = link_functions.regs_description_list_add_new(regs_table_scd41_reg);
   link_functions.preinit_table_vars((u16)table_ind);
   scd41_driver_init(); // Initialize the SCD41 driver
   return result;
}

static int scd41_task_deinit(void){
   int result = 0;
   regs_global->vars.current_state[0] &= ~((u32)CS0_TASK_ACTIVE_SCD41);
   return result;
}

void scd41_task(void *arg){
   uint32_t signal_value;
   u64 task_counter = 0u;
   scd41_task_init();
   u8 co2_level_captured = 0u;
   u32 prev_signal = 0;
   //link_functions.os_thread_signal_set(wireless_control_handle_id, WIRELESS_TASK_STOP_WIFI, &prev_signal);
   while (1)   {
      struct timeval tv;
      link_functions.os_thread_delay(2500);
      link_functions.os_log_info(TAG, "Starting SCD41 measurement cycle");
      if (gettimeofday(&tv, NULL) != 0)      {
         link_functions.os_log_error(TAG, "Failed to obtain time");
      } else {
         u32 minutes_of_the_day = tv.tv_sec / 60;
         uint16_t co2_level = 0;
         float humidity = 0.0f;
         float temperature = 0.0f;
         esp_err_t start_result = scd41_send_command(SCD41_CMD_MEASURE_SINGLE_SHOT);
         if (start_result != ESP_OK) {
            link_functions.os_log_error(TAG, "Failed to start measurement: %s", esp_err_to_name(start_result));
         }
         link_functions.os_thread_delay(SCD41_SINGLE_SHOT_TIME_MS);
         if (scd41_read_measurement(&co2_level, &humidity, &temperature) == ESP_OK)         {
            handle_scd_data(co2_level, humidity, temperature, &co2_level_captured);
         } else {
            link_functions.os_log_error(TAG, "Failed to read CO2 level");
         }
         handle_sleeping(minutes_of_the_day);
         link_functions.os_log_debug(TAG, "sec of the day %u", tv.tv_sec);
      }
      if (link_functions.os_thread_signal_wait(SLEEP_TASK_STOP_CHILD_PROCCES, &signal_value, SCD41_TASK_PERIOD_MS) == pdTRUE)      {
         if (signal_value & SLEEP_TASK_STOP_CHILD_PROCCES)         {
            scd41_task_deinit();
            link_functions.os_thread_terminate(link_functions.os_thread_get_id());
         }
      }
#if !SLEEP_IS_ACTIVE
      co2_level_captured=0u;
#endif
      task_counter++;
   }
}
static int store_array_of_co2_levels(uint16_t co2_level){
   int result = 0;
   u16 index = scd41_reg->vars.scd41_index_in_array;
   u16 temp_co2_level[SCD41_ARRAY_SIZE];
   link_functions.os_log_debug(TAG, "Storing CO2 level %u at index %u", co2_level, index);
   regs_copy_safe(&temp_co2_level, &scd41_reg->vars.scd41_co2_array, sizeof(temp_co2_level));
   temp_co2_level[index] = co2_level;
   index++;
   if (index >= SCD41_ARRAY_SIZE) {
      index = 0u;
      u32 prev_value = 0;
      for(u8 i = 0u; i < SCD41_ARRAY_SIZE; i++)      {
         link_functions.os_log_info(TAG, "CO2 Level[%u]: %u ppm", i, temp_co2_level[i]);
      }
      link_functions.os_thread_signal_set(wireless_control_handle_id, WIRELESS_TASK_START_WIFI,&prev_value);
      link_functions.os_thread_delay(35000); /*wait for wifi to start */
      u16 reg_ind = (u16)regs_description_get_index_by_address(&scd41_reg->vars.scd41_co2_array);
      u8 reg_num = 1u; // Number of registers to send
      u32 signal = (u32)TELEGRAM_SEND_REG_BY_ID | ((reg_ind << 16u) & 0xffff0000) | ((reg_num << 8u) & 0xff00);
      prev_value = 0;
      link_functions.os_thread_signal_set(telegram_handle_id, signal, &prev_value);
   }
   regs_description_write_value_by_address(&scd41_reg->vars.scd41_index_in_array, (const u8 *)&index);
   regs_description_write_value_by_address(&scd41_reg->vars.scd41_co2_array, (const u8 *)&temp_co2_level);
   return result;
}
static int handle_scd_data(uint16_t co2_level, float humidity, float temperature, u8 *co2_level_captured){
   int result = 0;
   link_functions.os_log_debug(TAG, "CO2 Level: %u ppm, Humidity: %.2f%%, Temperature: %.2f°C", co2_level, humidity, temperature);
   scd41_reg->vars.scd41_co2_level = co2_level;
   scd41_reg->vars.scd41_humidity = humidity;
   scd41_reg->vars.scd41_temperature = temperature;
   link_functions.os_log_info(TAG, "CO2 Level: %u ppm, Humidity: %.2f%%, Temperature: %.2f°C", co2_level, humidity, temperature);
   if (*co2_level_captured == 0u) {
      store_array_of_co2_levels(co2_level);
      if((co2_level > 1000)||(humidity < 30.0f)||(temperature < 17.0f)) {
         u32 prev_value = 0;
         link_functions.os_thread_signal_set(wireless_control_handle_id, WIRELESS_TASK_START_WIFI,&prev_value);
         link_functions.os_thread_delay(35000); /*wait for wifi to start */
         u16 reg_ind = (u16)regs_description_get_index_by_address(&scd41_reg->vars.scd41_co2_level);
         u8 reg_num = 3u; // Number of registers to send
         u32 signal = (u32)TELEGRAM_SEND_REG_BY_ID | ((reg_ind << 16u) & 0xffff0000) | ((reg_num << 8u) & 0xff00);
         prev_value = 0;
         link_functions.os_thread_signal_set(telegram_handle_id, signal, &prev_value);
      }
      *co2_level_captured = 1u; // Set flag to indicate message has been sent
   }
   return result;
}
static int handle_sleeping(u32 minutes_of_the_day){
   int result = 0;
   u32 interval_minute = scd41_reg->vars.scd41_measur_interval;
   if (interval_minute > MIN_WORK_TIME_MINUTE)   {
      u32 time_gap = minutes_of_the_day % interval_minute;
      if (time_gap >= MIN_WORK_TIME_MINUTE)      {
         u32 sleep_time_minutes = interval_minute - time_gap;
#if SLEEP_IS_ACTIVE
         if (sleep_time_minutes)         {
            u32 sleep_time_sec = sleep_time_minutes * 60;
            u32 prev_value = 0;
            u32 signal = (u32)SLEEP_TASK_DEEP_SLEEP_FOR_N_SEC | ((sleep_time_sec << 16u) & 0xffff0000);
            link_functions.os_thread_signal_set(sleep_control_handle_id, signal, &prev_value);
         }
#endif
      } // do nothing,dont sleep
   } // do nothing,dont sleep
   return result;
}

static esp_err_t scd41_driver_init(void){
   // Initialize I2C (configure pins, frequency, etc.)
   i2c_config_t conf = {
       .mode = I2C_MODE_MASTER,
       .sda_io_num = PIN_SDA,
       .scl_io_num = PIN_SCL,
       .sda_pullup_en = GPIO_PULLUP_ENABLE,
       .scl_pullup_en = GPIO_PULLUP_ENABLE,
       .master.clk_speed = 100000, // 100 kHz
   };
   i2c_param_config(I2C_NUM_0, &conf);
   i2c_driver_install(I2C_NUM_0, conf.mode, 0, 0, 0);
   return scd41_send_command(SCD41_CMD_STOP_PERIODIC_MEASUREMENT);
}

static esp_err_t scd41_send_command(u16 command) {
   u8 cmd[] = {(command >> 8) & 0xFF, command & 0xFF};
   i2c_cmd_handle_t handle = i2c_cmd_link_create();
   i2c_master_start(handle);
   i2c_master_write_byte(handle, (SCD41_I2C_ADDRESS << 1) | I2C_MASTER_WRITE, true);
   i2c_master_write(handle, cmd, sizeof(cmd), true);
   i2c_master_stop(handle);
   esp_err_t ret = i2c_master_cmd_begin(I2C_NUM_0, handle, pdMS_TO_TICKS(1000));
   i2c_cmd_link_delete(handle);
   return ret;
}

static esp_err_t scd41_read_measurement(uint16_t *co2_ppm, float *humidity, float *temperature) {
   uint8_t cmd[] = {(SCD41_CMD_READ_MEASUREMENT >> 8) & 0xFF, SCD41_CMD_READ_MEASUREMENT & 0xFF};
   uint8_t data[9]; // 6 bytes for CO2, temperature, humidity + 3 CRC bytes

   // Send read measurement command
   i2c_cmd_handle_t handle = i2c_cmd_link_create();
   i2c_master_start(handle);
   i2c_master_write_byte(handle, (SCD41_I2C_ADDRESS << 1) | I2C_MASTER_WRITE, true);
   i2c_master_write(handle, cmd, sizeof(cmd), true);
   i2c_master_stop(handle);
   esp_err_t ret = i2c_master_cmd_begin(I2C_NUM_0, handle, pdMS_TO_TICKS(1000));
   i2c_cmd_link_delete(handle);
   if (ret != ESP_OK)   {
      ESP_LOGE(TAG, "Failed to send read measurement command");
      return ret;
   }
   // Read measurement data
   handle = i2c_cmd_link_create();
   i2c_master_start(handle);
   i2c_master_write_byte(handle, (SCD41_I2C_ADDRESS << 1) | I2C_MASTER_READ, true);
   i2c_master_read(handle, data, sizeof(data), I2C_MASTER_LAST_NACK);
   i2c_master_stop(handle);
   ret = i2c_master_cmd_begin(I2C_NUM_0, handle, pdMS_TO_TICKS(1000));
   i2c_cmd_link_delete(handle);
   if (ret != ESP_OK)   {
      link_functions.os_log_error(TAG, "Failed to read measurement data");
      return ret;
   }

   // Parse CO2 value (first two bytes)
   *co2_ppm = (data[0] << 8) | data[1];
   link_functions.os_log_debug(TAG, "CO2 Level: %u ppm", *co2_ppm);

   uint16_t raw_humidity = (data[6] << 8) | data[7];
   *humidity = ((float)raw_humidity * 100) / 65535.0;

   uint16_t raw_temperature = (data[3] << 8) | data[4];
   *temperature = -45.0 + ((float)raw_temperature * 175.0) / 65535.0;

   return ESP_OK;
}

#endif /* SCD41_C */
