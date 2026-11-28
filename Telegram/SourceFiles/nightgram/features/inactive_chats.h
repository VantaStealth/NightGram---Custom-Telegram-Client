#pragma once

#include "base/basic_types.h"
#include "dialogs/dialogs_common.h"

namespace Dialogs {
class Row;
} // namespace Dialogs

namespace NightGram {

[[nodiscard]] bool IsDialogRowInactive(
	not_null<Dialogs::Row*> row,
	FilterId filterId);

} // namespace NightGram
