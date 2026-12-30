#ifndef APP_CLEANUP_H
#define APP_CLEANUP_H

#include "home_layout.h"

/* Once per startup: note the installed apps, and delete what apps that were removed left in /Data. An app has to be
 * gone at two startups in a row. Returns how many apps were cleaned up after. */
int app_cleanup_run(home_app_fn app, void *context);

#endif
