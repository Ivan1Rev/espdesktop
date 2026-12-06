#pragma once

// The TradingView chart sheet (phase P6, mock-up 06): the info feed's
// `trading` kind (components/espdesktop/info_state.h) as a candle chart with
// timeframe and symbol chips. Opened by an app card with app_sheet=trading.
// Registering it asks the companion for prices (feature "info:trading").

namespace espdesktop::sheets {

void register_trading_sheet();

}  // namespace espdesktop::sheets
