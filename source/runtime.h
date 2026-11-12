#ifndef PACKAGE_MANAGER_RUNTIME_H
#define PACKAGE_MANAGER_RUNTIME_H
/* The dedicated extension activity is enabled only for supported firmware. */
int pm_runtime_activity(const char *firmware_record);
/* Legacy launcher lookup retained for compatibility tests; -1 if unknown. */
int pm_launcher_activity(const char *launcher_record);
#endif
