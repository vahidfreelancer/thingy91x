#ifndef APP_H
#define APP_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the active application profile and its required subsystems.
 *
 * @return 0 on success, negative POSIX error code on failure.
 */
int app_init(void);

/**
 * @brief Enter the active application profile execution lifecycle.
 */
void app_run(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_H */
