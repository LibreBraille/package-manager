#ifndef PM_REPOS_H
#define PM_REPOS_H
#include "pm.h"
int pm_repos_load(const char *root, PmRepos *repos, char *error, size_t error_size);
void pm_repos_free(PmRepos *repos);
int pm_repos_add(const char *root, const char *name, const char *url, char *error, size_t error_size);
int pm_repos_toggle(const char *root, const PmRepo *repo, char *error, size_t error_size);
int pm_repos_remove(const char *root, const PmRepo *repo, char *error, size_t error_size);
int pm_repos_address(const char *root, const PmRepo *repo, const char *url, char *error, size_t error_size);
#endif
