#ifndef PACKAGE_MANAGER_MODEL_H
#define PACKAGE_MANAGER_MODEL_H
#include <stddef.h>

typedef struct {
    char *name, *version, *installed, *description, *repository, *depends, *size;
    int available, upgradable, reboot;
    /* bread: the package carries a Bread-Targets stamp. bread_feed: available
     * from a feed in bread.conf, which bread-target selected for this unit.
     * mismatch: installed Bread package whose targets no longer match. */
    int bread, bread_feed, mismatch;
} PmPackage;
typedef struct { PmPackage *items; size_t count; unsigned long revision; int stale; } PmCatalog;
typedef enum { PM_LOAD, PM_REFRESH, PM_PLAN_INSTALL, PM_PLAN_REMOVE, PM_PLAN_UPDATE, PM_PLAN_ALL, PM_APPLY } PmAction;
typedef struct {
    int ready, reboot;
    PmAction action;
    char package[128];
    char *text;
} PmPlan;
typedef struct {
    char name[128], url[2048], path[4096];
    int enabled, managed, writable;
    size_t line;
    unsigned long long snapshot;
} PmRepo;
typedef struct { PmRepo *items; size_t count; } PmRepos;
#endif
