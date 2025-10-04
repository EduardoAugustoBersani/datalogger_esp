#include <Arduino.h>
#include "FS.h"
#include "SD.h"
#include "SPI.h"
#include <driver/rtc_cntl.h>

#define CS_PIN 5

#define UART_RX2 17
#define UART_TX2 16

typedef struct __data_payload_t
{
    char data[512];
    size_t size;

} data_payload_t;

QueueHandle_t queueSerialNordianRx = NULL;

SemaphoreHandle_t sdCardMutex = NULL;

TaskHandle_t nordianRxTask = NULL;
TaskHandle_t sdCardTxTask = NULL;

bool is_file_name = false;
volatile bool sd_can_write = true;

void serialNordianRx(void *arg);
void sdCardTx(void *arg);
void getDatetime(const char* line, char* time_str);

void getDatetime(const char* line, char* time_str) {
    char* inicio = strchr(line, '(');
    if (inicio == NULL) {
      time_str[0] = '\0';
        return;
    }

    char* fim = strchr(inicio, '.');
    if (fim == NULL) {
      time_str[0] = '\0';
        return;
    }

    int tamanho = fim - inicio - 1;
    if (tamanho != 8) {
      time_str[0] = '\0';
        return;
    }

    int horas, minutos, segundos;
    if (sscanf(inicio + 1, "%2d:%2d:%2d", &horas, &minutos, &segundos) == 3) {
        sprintf(time_str, "%02d%02d%02d", horas, minutos, segundos);
        is_file_name = true;
    } else {
        time_str[0] = '\0';
    }
}

void serialNordianRx(void *arg) {
  data_payload_t serial_data_rx = {0};
  size_t serial_data_size = 0;
  uint8_t serial_byte;
  uint16_t current_index = 0;
  unsigned int current_time = 0;

  while (true) {
    while (Serial2.available()) {
      serial_byte = Serial2.read();

      serial_data_rx.data[current_index] = serial_byte;
      current_index++;

      if (serial_byte == '\n'|| current_index >= sizeof(serial_data_rx.data)) {
        serial_data_rx.data[current_index] = '\0';
        serial_data_rx.size = current_index;

        if(xQueueSend(queueSerialNordianRx, &serial_data_rx, pdMS_TO_TICKS(100)) == pdFAIL) {
          xQueueReset(queueSerialNordianRx);
          vTaskDelay(pdMS_TO_TICKS(100));
          if(xQueueSend(queueSerialNordianRx, &serial_data_rx, pdMS_TO_TICKS(100)) == pdFAIL) {
            Serial.println("Error enqueue queueSerialNordianRx");
          }
        }

        serial_data_rx = {0};
        current_index = 0;
      }
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void sdCardTx(void *arg) {
  data_payload_t nordian_serial_data_tx = {0};
  char path_file_name[32];
  char time_str[16];

  while (true) {
    if(xQueueReceive(queueSerialNordianRx, &nordian_serial_data_tx, pdMS_TO_TICKS(10)) == pdPASS) {

      if (!is_file_name) {
        getDatetime(nordian_serial_data_tx.data, time_str);
      }

      if (is_file_name && sd_can_write) {
        xSemaphoreTake(sdCardMutex, portMAX_DELAY);

        sprintf(path_file_name, "/log_base_%s.txt", time_str);

        File file = SD.open(path_file_name, FILE_APPEND);

        if (!file) {
          ESP_LOGE("[SD]", "FALHA AO ABRIR ARQUIVO");
          xSemaphoreGive(sdCardMutex);
          break;
        }

        if (file.write((uint8_t*)nordian_serial_data_tx.data, nordian_serial_data_tx.size) > 0) {
          ESP_LOGI("[SD]", "GRAVOU");
        } else {
          ESP_LOGE("[SD]", "FALHA AO GRAVAR");
        }

        if (file.size() > 10485760) {
          ESP_LOGW("[SD]", "TAMANHO DO ARQUIVO ACIMA DE 10 MB!");
          is_file_name = false;
        }

        file.close();

        xSemaphoreGive(sdCardMutex);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

int custom_log_vprintf(const char* fmt, va_list args) {
  char log_buffer[512];
  int len = vsnprintf(log_buffer, sizeof(log_buffer), fmt, args);

  Serial.write(log_buffer, len);

  return len;
}

void IRAM_ATTR bod_isr(void*z)
{
  sd_can_write = false;

  abort();
}

void init_bod()
{
    uint32_t value = 0;
    value |= (1<<30);//Ativa o BOD
    value |= (2<<16);//Ciclos de espera, precisa ser >1 & <1024
    value |= (1<<15);//Desativa o RF
    value |= (7<<27);//Nivel de trigger (2.8V). Para 2.43V ficaria (0<<27)
    //Configura o registrador do BOD
    (*(volatile uint32_t *)(0x3FF480D4)) |= value;
    //Configura a ISR (bod_isr) pro BOD
    rtc_isr_register(bod_isr, NULL, (1<<7), 1); // Usando o núcleo 1
    //Habilita a interrupcao do BOD
    (*(volatile uint32_t *)(0x3FF4803C)) |= (1<<7);
}

void setup() {

  Serial.begin(115200);  

  Serial2.setRxBufferSize(4096);
  Serial2.begin(115200, SERIAL_8N1, UART_RX2, UART_TX2);

  esp_log_level_set("*", ESP_LOG_INFO);

  esp_log_set_vprintf(custom_log_vprintf);

  sdCardMutex = xSemaphoreCreateMutex();

  queueSerialNordianRx = queueSerialNordianRx == NULL ? xQueueCreate(8, sizeof(data_payload_t)) : queueSerialNordianRx;
  if(queueSerialNordianRx == NULL) {
    Serial.println("queueSerialNordianRx ERROR");
  }

  /* Inicializa cartao SD */
  while (!SD.begin(CS_PIN)) {

    ESP_LOGE("[SD]", "FALHA NA INICIALIZACAO");

    vTaskDelay(pdMS_TO_TICKS(2000));
  }

  ESP_LOGI("[SD]", "INICIALIZOU!!");

  init_bod();

  /* Task que realiza leitura da serial do Nordian */
  xTaskCreatePinnedToCore(  serialNordianRx,
                            "serial_nordian_rx",
                            10240,
                            NULL,
                            (6ULL | portPRIVILEGE_BIT),
                            &nordianRxTask,
                            APP_CPU_NUM); // Mesmo core do Loop

  /* Task que realiza a escrita no cartao SD*/
  xTaskCreatePinnedToCore(  sdCardTx,
                            "sd_card_tx",
                            10240,
                            NULL,
                            (5ULL | portPRIVILEGE_BIT),
                            &sdCardTxTask,
                            APP_CPU_NUM);

}

void loop() {

  vTaskDelay(1000 / portTICK_PERIOD_MS);
}