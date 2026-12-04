/* wolfSSL's configure generates wolfssl/options.h; CykOS builds wolfSSL with
 * WOLFSSL_USER_SETTINGS instead, so this stand-in just pulls in those
 * settings for programs (curl) that include options.h. */
#ifndef CYKOS_WOLFSSL_OPTIONS_H
#define CYKOS_WOLFSSL_OPTIONS_H
#ifndef WOLFSSL_USER_SETTINGS
#define WOLFSSL_USER_SETTINGS
#endif
#include "user_settings.h"
#endif
