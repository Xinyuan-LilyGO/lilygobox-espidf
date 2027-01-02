/*
 * @Description: 主屏幕与底部停靠栏应用目录数据实现
 */
#include "app/app_catalog.h"

namespace lilygo_box::app {
namespace {

constexpr AppEntry kHomeAppEntries[] = {
    {.id = "cit", .title = "CIT", .subtitle = "Hardware self-test entry"},
    {.id = "radio", .title = "Radio", .subtitle = "Radio module control"},
    {.id = "music", .title = "Music", .subtitle = "Audio UI placeholder"},
    {.id = "files", .title = "Files", .subtitle = "File manager"},
    {.id = "compass", .title = "Compass", .subtitle = "Compass navigation"},
    {.id = "agent", .title = "Agent", .subtitle = "Agent chat"},
    {.id = "cast", .title = "Cast", .subtitle = "Screen cast"},
};

constexpr AppEntry kDockAppEntries[] = {
    {.id = "camera", .title = "Camera", .subtitle = "Camera shortcut"},
    {.id = "settings", .title = "Settings", .subtitle = "System settings"},
};

constexpr size_t kHomeAppEntryCount =
    sizeof(kHomeAppEntries) / sizeof(kHomeAppEntries[0]);
constexpr size_t kDockAppEntryCount =
    sizeof(kDockAppEntries) / sizeof(kDockAppEntries[0]);
static_assert(kHomeAppEntryCount <= kMaxAppEntryCount);
static_assert(kDockAppEntryCount <= kMaxAppEntryCount);

const AppCatalog kHomeAppCatalog = {
    .entries = kHomeAppEntries,
    .entry_count = kHomeAppEntryCount,
};

const AppCatalog kDockAppCatalog = {
    .entries = kDockAppEntries,
    .entry_count = kDockAppEntryCount,
};

}  // namespace

const AppCatalog& GetHomeAppCatalog() { return kHomeAppCatalog; }

const AppCatalog& GetDockAppCatalog() { return kDockAppCatalog; }

const AppCatalog& GetAppCatalog() { return GetHomeAppCatalog(); }

}  // namespace lilygo_box::app
