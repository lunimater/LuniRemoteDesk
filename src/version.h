#pragma once
// Single source of truth for the app version (also used by the .rc file).
#define LRD_VERSION_MAJOR 0
#define LRD_VERSION_MINOR 9
#define LRD_VERSION_PATCH 17
#define LRD_STR2(x) #x
#define LRD_STR(x) LRD_STR2(x)
#define LRD_VERSION_STRING LRD_STR(LRD_VERSION_MAJOR) "." LRD_STR(LRD_VERSION_MINOR) "." LRD_STR(LRD_VERSION_PATCH)
#define LRD_PRODUCT_NAME "LuniRemoteDesk"
// GitHub repository ("owner/name") whose releases the app offers as updates.
// Empty: no online check unless the user enters one under Updates.
#define LRD_GITHUB_REPO "lunimater/LuniRemoteDesk"
