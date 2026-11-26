#pragma once

#include <stdint.h>

#define GIT_PUSH_TTL_US INT64_C(10000000)
#define GIT_PUSH_REPO_CAPACITY 25
#define GIT_PUSH_BRANCH_CAPACITY 33

typedef enum { GIT_PUSH_DISABLED, GIT_PUSH_OK, GIT_PUSH_NO_UPSTREAM, GIT_PUSH_UNKNOWN } git_push_state_t;

typedef struct {
    git_push_state_t state;
    uint32_t ahead;
    char repo[GIT_PUSH_REPO_CAPACITY];
    char branch[GIT_PUSH_BRANCH_CAPACITY];
} git_push_t;
