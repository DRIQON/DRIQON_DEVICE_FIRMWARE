#ifndef DRIQON_ENVIRONMENT_H
#define DRIQON_ENVIRONMENT_H

// PlatformIO selects the environment through build_flags. For Arduino IDE,
// select exactly one by uncommenting one selector below. When compiling in
// Arduino IDE, DEVELOPMENT is the default until changed here.
#ifndef DRIQON_PLATFORMIO_BUILD
#define DRIQON_ENV_DEVELOPMENT
// #define DRIQON_ENV_TEST
// #define DRIQON_ENV_PRODUCTION
#endif

#if (defined(DRIQON_ENV_DEVELOPMENT) + defined(DRIQON_ENV_TEST) + defined(DRIQON_ENV_PRODUCTION)) != 1
#error "Exactly one DRIQON environment must be selected in environment.h"
#endif

#if defined(DRIQON_ENV_DEVELOPMENT)
#define DRIQON_ENV_NAME "DEVELOPMENT"
#define DRIQON_API_BASE_URL "https://dev.driqon.in"
#elif defined(DRIQON_ENV_TEST)
#define DRIQON_ENV_NAME "TEST"
// The project does not contain a TEST API URL. Set this to the actual
// backend URL before selecting DRIQON_ENV_TEST; do not guess the domain.
#ifndef DRIQON_TEST_API_BASE_URL
#error "Set DRIQON_TEST_API_BASE_URL to the actual TEST backend URL"
#endif
#define DRIQON_API_BASE_URL DRIQON_TEST_API_BASE_URL
#elif defined(DRIQON_ENV_PRODUCTION)
#define DRIQON_ENV_NAME "PRODUCTION"
// api.driqon.in is referenced as the production API in existing firmware comments.
#define DRIQON_API_BASE_URL "https://api.driqon.in"
#endif

// The backend provisions the MQTT host. The only hostname source is its response.
// 8883 is the existing TLS default used throughout the firmware.
#define DRIQON_MQTT_HOST ""
#define DRIQON_MQTT_PORT 8883

#endif // DRIQON_ENVIRONMENT_H
