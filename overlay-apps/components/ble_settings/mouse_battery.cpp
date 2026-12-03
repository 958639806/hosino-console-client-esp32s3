/* SPDX-License-Identifier: Apache-2.0 */
#include "system_status.hpp"

extern "C" int hosino_mouse_battery_percent(void)
{
    brookesia::system_status::Snapshot status;
    if (!brookesia::system_status::get_snapshot(status) || !status.battery_valid) return -1;
    return status.battery_percent;
}
