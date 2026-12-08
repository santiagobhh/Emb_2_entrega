/**
 * @file data_store.h
 * @brief Cola de salida persistente store-and-forward en MicroSD (JSON Lines) y contador seq NVS.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Características principales:
 *   - Contador monotónico único por dispositivo (data_store_next_seq), respaldado en NVS
 *     (clave "seq_hint" cada 10 números y al cerrar) y por inspección de la SD al arranque.
 *   - Archivos /sdcard/outbox/outbox_NNNNNN.csv con una fila por mensaje y el JSON
 *     exacto en payload_json. Los JSONL históricos también se pueden reenviar.
 *   - Rotación a los 256 KB o al cambiar el día UTC (cuando EVT_TIME_VALID está activo).
 *   - Retención: borra archivos íntegros totalmente confirmados por posición con > 7 días
 *     o los más antiguos si el espacio libre en SD baja del 10 %.
 *   - fsync controlado: fflush en cada línea, fsync cada 10 líneas o 5 s, y al rotar/cerrar.
 *   - Anillo en RAM de 64 mensajes cuando la SD está desmontada o llena; reintento de montaje
 *     cada 10 s desde store_writer_task sin reiniciar el sistema.
 */

#ifndef DATA_STORE_H
#define DATA_STORE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Capacidad de cola entre data_pipeline_task y store_writer_task. */
#define DATA_STORE_QUEUE_DEPTH      16

/** @brief Capacidad del buffer JSON incluido el terminador NUL (1215 bytes de payload). */
#define DATA_STORE_MAX_LINE_LEN     1216

/** @brief Capacidad del anillo de respaldo en RAM ante fallo o extracción de SD. */
#define DATA_STORE_RAM_RING_CAP     64

/** @brief Estadísticas operativas y de latencia de escritura en SD. */
typedef struct {
    uint32_t seq_current;       ///< Último número de secuencia asignado
    uint32_t ack_seq;           ///< Mayor seq observado con PUBACK; diagnóstico, no filtro
    uint32_t write_count;       ///< Cantidad de escrituras en SD medidas
    uint32_t write_us_avg;      ///< Duración promedio de escritura SD (us)
    uint32_t write_us_max;      ///< Duración máxima observada de escritura SD (us)
    uint32_t ram_ring_used;     ///< Mensajes actualmente retenidos en anillo RAM
    uint32_t dropped_count;     ///< Mensajes descartados por anillo lleno o cola saturada
    uint32_t remount_count;     ///< Cantidad de remontajes exitosos en caliente
    uint32_t generated_count;   ///< Intentos de generar una trama local desde el arranque
    uint32_t enqueued_count;    ///< Tramas aceptadas por la cola del escritor
    uint32_t generation_drops;  ///< Fallos de secuencia, serialización o validación antes del envío a cola
    uint32_t sd_appends;        ///< Líneas escritas con fflush exitoso, incluye drenaje de RAM
    uint32_t fsync_errors;      ///< Fallos de sincronización del archivo de salida
    bool     sd_available;      ///< true si la SD está montada y con espacio
    bool     sd_full;           ///< true si la SD está llena con datos sin confirmar
    bool     free_pct_valid;    ///< Se pudo consultar el espacio de la tarjeta actual
    uint32_t free_pct;          ///< Porcentaje de espacio libre estimado en SD
} data_store_stats_t;

/** Identifica un registro seleccionado. file_idx=0 indica respaldo en RAM. */
typedef struct {
    uint32_t seq;
    uint32_t media_epoch;
    uint32_t file_idx;
    uint32_t end_offset;
} data_store_delivery_t;

/**
 * @brief Inicializa NVS para seq_hint/ack_seq, recupera el estado desde SD y lanza store_writer_task (Core 1, Pri 1).
 *        Debe llamarse después de sdcard_logger_init() y time_service_init().
 * @return ESP_OK si la inicialización fue correcta.
 */
esp_err_t data_store_init(void);

/**
 * @brief Asigna el siguiente número de secuencia monotónico del dispositivo (thread-safe, sin bloquear en NVS).
 * @return Entero monotónico >= 1, o 0 si se agotó el contador.
 */
uint32_t data_store_next_seq(void);

/** Última secuencia conocida, incluida la recuperación. Lectura sin mutex. */
uint32_t data_store_latest_seq(void);

/** Cuenta una trama generada que no pudo serializarse. */
void data_store_note_serialization_drop(void);

/** Contador de transiciones de E/S del outbox. Impar mientras escribe/sincroniza. */
uint32_t data_store_write_epoch(void);

/**
 * @brief Envía una trama JSON a la cola de escritura de store_writer_task (timeout 0, no bloqueante).
 * @param[in] line Cadena JSON terminada en '\0' (sin '\n').
 * @param[in] seq  Número de secuencia asignado a la trama.
 * @return ESP_OK si fue encolada; ESP_ERR_TIMEOUT si la cola de 16 elementos está llena.
 */
esp_err_t data_store_enqueue(const char *line, uint32_t seq);

/**
 * @brief Persiste una trama JSON con su seq en la SD (o en el anillo RAM si SD no está disponible).
 *        Debe invocarse desde store_writer_task, que espera el mutex del almacén.
 * @param[in] line Cadena JSON terminada en '\0'.
 * @param[in] seq  Número de secuencia de la trama.
 * @return ESP_OK si se almacenó (en SD o anillo RAM); ESP_FAIL en error irrecuperable.
 */
esp_err_t data_store_append(const char *line, uint32_t seq);

/**
 * @brief Selecciona primero la siguiente línea física de SD y luego el respaldo RAM.
 *        Los cursores son el último registro en vuelo de cada origen, o cero al reanudar.
 */
esp_err_t data_store_peek_pending(const data_store_delivery_t *after_sd, uint32_t after_ram_seq,
                                 char *buf, size_t cap, data_store_delivery_t *out);

/**
 * @brief Aplica un PUBACK en orden de envío. RAM se retira por identidad y SD por posición.
 *        ESP_ERR_INVALID_STATE indica que la posición pertenece a un montaje anterior.
 */
esp_err_t data_store_mark_acked(const data_store_delivery_t *record);

/**
 * @brief Retorna el mayor seq confirmado observado, para diagnóstico.
 */
uint32_t data_store_get_ack_seq(void);

/**
 * @brief Obtiene métricas de almacenamiento, tiempos de escritura y descartes.
 * @param[out] out_stats Estructura destino.
 */
void data_store_stats(data_store_stats_t *out_stats);

/** @brief Lee estadísticas sin esperar a que termine una operación de almacenamiento. */
bool data_store_try_stats(data_store_stats_t *out_stats);

/**
 * @brief Consume (lee y limpia) la bandera de error nuevo de SD para emitir el evento "sd_error".
 * @return true si ocurrió un fallo/llenado de SD que debe notificarse por MQTT.
 */
bool data_store_consume_sd_error(void);

/**
 * @brief Fuerza fsync en archivo activo y persiste seq_hint y ack_seq en NVS (cierre limpio).
 */
void data_store_flush(void);

/**
 * @brief Retorna el handle de store_writer_task para monitoreo de pila.
 */
TaskHandle_t data_store_get_writer_task_handle(void);

/**
 * @brief Retorna el instante (esp_timer_get_time en us) en que se encoló una muestra
 *        reciente para medir latencia muestra->PUBACK en tiempo real.
 * @return Timestamp us si está en la ventana reciente, o 0 si es un reenvío antiguo.
 */
int64_t data_store_get_sample_time_us(uint32_t seq);

#ifdef __cplusplus
}
#endif

#endif // DATA_STORE_H
