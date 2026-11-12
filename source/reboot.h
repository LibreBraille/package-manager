#ifndef PM_REBOOT_H
#define PM_REBOOT_H
/* Pending is conservative when boot identity is unavailable. */
int pm_reboot_pending(const char *root);
/* Return 0 on durable success, -1 on error; never erase existing state. */
int pm_reboot_mark(const char *root);
#endif
