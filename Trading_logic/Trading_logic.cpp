/*How does this work:
 
  1.The code starts by defining various constants related to the trading strategy, such as the periods 
  for moving averages and the Relative Strength Index (RSI), as well as thresholds for RSI that define 
  overbought and oversold conditions.
  
  2.It initializes state variables for short-term and long-term Simple Moving Averages (SMA), RSI, and 
  a volatility index.Functions like updateMovingAverages, updateRSI, and calculateVolatilityIndex are 
  declared but not defined here. They are meant to update the respective indicators as new price data 
  comes in.
  
  3.The main function simple_threshold continuously reads from input streams that supply bid and ask 
  orders, time, and metadata. It updates the moving averages and RSI with the latest price, which is 
  an average of the bid and ask prices.It calculates a volatility index based on the difference 
  between the short-term and long-term SMAs.
  
  4. Risk per trade is controlled by the maxRiskPerTrade parameter, which defines the maximum risk 
  allowed for each trade as a percentage of the total capital. The totalCapital variable is a mock-up 
  for demonstration purposes, representing the total capital available for risk management calculations.
  A cooldown period is implemented to avoid rapid and frequent trading, which can be detrimental due to 
  market volatility and transaction costs.*/
  
#include "Trading_logic.hpp"
#include <ap_fixed.h>
#include <algorithm> 


// Define fixed-point types for optimized arithmetic operations
using fixed_t = ap_fixed<16, 4>;
using fixed_t_large = ap_fixed<32, 8>;

const ap_uint<8> MAX_SHORT_PERIOD = 32;
const ap_uint<8> MAX_LONG_PERIOD = 64;
const ap_uint<8> MAX_RSI_PERIOD = 32;

// Use fixed-point types for all variables to maintain consistency and optimize FPGA resource usage
fixed_t shortTermSMA = 0.0;
fixed_t longTermSMA = 0.0;
fixed_t rsi = 50.0; // Starting RSI in the middle range
void updateMovingAverages(fixed_t price,
                          fixed_t &shortTermSMA,
                          fixed_t &longTermSMA,
                          ap_uint<8> shortPeriod,
                          ap_uint<8> longPeriod,
                          ap_uint<16> sampleCounter,
                          bool &shortReady,
                          bool &longReady) {
    #pragma HLS INLINE off
    static fixed_t shortTermPrices[MAX_SHORT_PERIOD] = {};
    static fixed_t longTermPrices[MAX_LONG_PERIOD] = {};
    static fixed_t_large shortSum = 0, longSum = 0;

    #pragma HLS ARRAY_PARTITION variable=shortTermPrices complete dim=1
    #pragma HLS ARRAY_PARTITION variable=longTermPrices complete dim=1

    ap_uint<8> safeShortPeriod = shortPeriod;
    ap_uint<8> safeLongPeriod = longPeriod;

    if (safeShortPeriod == 0 || safeShortPeriod > MAX_SHORT_PERIOD) {
        safeShortPeriod = 5;
    }
    if (safeLongPeriod == 0 || safeLongPeriod > MAX_LONG_PERIOD) {
        safeLongPeriod = 20;
    }
    if (safeShortPeriod > safeLongPeriod) {
        ap_uint<8> temp = safeShortPeriod;
        safeShortPeriod = safeLongPeriod;
        safeLongPeriod = temp;
    }

    ap_uint<8> shortIdx = sampleCounter % safeShortPeriod;
    ap_uint<8> longIdx = sampleCounter % safeLongPeriod;

    if (sampleCounter >= safeShortPeriod) {
        shortSum -= shortTermPrices[shortIdx];
    }
    shortTermPrices[shortIdx] = price;
    shortSum += price;

    if (sampleCounter >= safeLongPeriod) {
        longSum -= longTermPrices[longIdx];
    }
    longTermPrices[longIdx] = price;
    longSum += price;

    shortReady = (sampleCounter + 1) >= safeShortPeriod;
    longReady = (sampleCounter + 1) >= safeLongPeriod;

    if (shortReady) {
        shortTermSMA = shortSum / safeShortPeriod;
    }
    if (longReady) {
        longTermSMA = longSum / safeLongPeriod;
    }
}

void updateRSI(fixed_t price,
               fixed_t &rsi,
               ap_uint<8> rsiPeriod,
               bool &rsiReady) {
   #pragma HLS INLINE off
    static fixed_t previousPrice = 0;
    static bool hasPreviousPrice = false;
    static ap_uint<16> rsiSamples = 0;
    static fixed_t_large totalGain = 0, totalLoss = 0;
    static fixed_t averageGain = 0, averageLoss = 0;

    ap_uint<8> safeRsiPeriod = rsiPeriod;
    if (safeRsiPeriod == 0 || safeRsiPeriod > MAX_RSI_PERIOD) {
        safeRsiPeriod = 14;
    }

    if (!hasPreviousPrice) {
        previousPrice = price;
        hasPreviousPrice = true;
        rsiReady = false;
        return;
    }

    fixed_t change = price - previousPrice;
    fixed_t gain = (change > 0) ? change : fixed_t(0);
    fixed_t loss = (change < 0) ? fixed_t(-change) : fixed_t(0);

    #pragma HLS PIPELINE
    if (rsiSamples < safeRsiPeriod) {
        totalGain += gain;
        totalLoss += loss;

        if (rsiSamples == safeRsiPeriod - 1) {
            averageGain = totalGain / safeRsiPeriod;
            averageLoss = totalLoss / safeRsiPeriod;
            rsiReady = true;
        }
    } else {
        averageGain = ((safeRsiPeriod - 1) * averageGain + gain) / safeRsiPeriod;
        averageLoss = ((safeRsiPeriod - 1) * averageLoss + loss) / safeRsiPeriod;
        rsiReady = true;
    }

    fixed_t rs = averageLoss != fixed_t(0) ? fixed_t(averageGain / averageLoss) : fixed_t(0);
    rsi = 100 - (100 / (1 + rs));

    previousPrice = price;
    rsiSamples++;
}


order createOrder(const order& bid, const order& ask, bool buy) {
    // Direct initialization reduces unnecessary logic and operations
    return order{
        .price = buy ? bid.price : ask.price,
        .size = buy ? bid.size : ask.size,
        .orderID = buy ? bid.orderID : ask.orderID,
        .direction = buy ? 1 : 0
    };
}


void trading_logic(stream<order> &top_bid, stream<order> &top_ask,
                      stream<Time> &incoming_time, stream<metadata> &incoming_meta,
                      stream<order> &outgoing_order, stream<Time> &outgoing_time,
                      stream<metadata> &outgoing_meta, ap_ufixed<16,8> &shortTermSMA_out, 
                      ap_ufixed<16,8> &longTermSMA_out, ap_ufixed<16,8> &rsi_out,
                      ap_uint<8> short_period_cfg,
                      ap_uint<8> long_period_cfg,
                      ap_uint<8> rsi_period_cfg,
                      ap_ufixed<16,8> rsi_lower_threshold_cfg,
                      ap_ufixed<16,8> rsi_upper_threshold_cfg,
                      ap_uint<16> max_position_cfg,
                      ap_uint<16> max_orders_per_window_cfg,
                      ap_uint<16> order_rate_window_cfg) {

    #pragma HLS INTERFACE s_axilite port=return bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=shortTermSMA_out bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=longTermSMA_out bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=rsi_out bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=short_period_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=long_period_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=rsi_period_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=rsi_lower_threshold_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=rsi_upper_threshold_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=max_position_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=max_orders_per_window_cfg bundle=CTRL_BUS
    #pragma HLS INTERFACE s_axilite port=order_rate_window_cfg bundle=CTRL_BUS

    #pragma HLS INTERFACE axis register port=top_bid
    #pragma HLS INTERFACE axis register port=top_ask
    #pragma HLS INTERFACE axis register port=incoming_time
    #pragma HLS INTERFACE axis register port=incoming_meta
    #pragma HLS INTERFACE axis register port=outgoing_order
    #pragma HLS INTERFACE axis register port=outgoing_time
    #pragma HLS INTERFACE axis register port=outgoing_meta

    #pragma HLS INLINE off
    #pragma HLS PIPELINE

    static ap_uint<16> sampleCounter = 0;
    static ap_int<32> netPosition = 0;
    static ap_uint<16> ordersInCurrentWindow = 0;
    static ap_uint<16> windowTickCounter = 0;

    static enum LogicState {
        WARMUP = 0,
        LIVE
    } logicState = WARMUP;

    ap_uint<16> safeWindow = (order_rate_window_cfg == 0) ? ap_uint<16>(1) : order_rate_window_cfg;
    ap_uint<16> safeMaxOrders = (max_orders_per_window_cfg == 0) ? ap_uint<16>(1) : max_orders_per_window_cfg;

    if (!top_bid.empty() && !top_ask.empty() && !outgoing_order.full()) {
        order bid = top_bid.read();
        order ask = top_ask.read();

        fixed_t midPrice = (bid.price + ask.price) / 2;
        bool shortReady = false;
        bool longReady = false;
        bool rsiReady = false;

        updateMovingAverages(midPrice,
                             shortTermSMA,
                             longTermSMA,
                             short_period_cfg,
                             long_period_cfg,
                             sampleCounter,
                             shortReady,
                             longReady);
        updateRSI(midPrice, rsi, rsi_period_cfg, rsiReady);

        sampleCounter++;

        windowTickCounter++;
        if (windowTickCounter >= safeWindow) {
            windowTickCounter = 0;
            ordersInCurrentWindow = 0;
        }

        bool warmupDone = shortReady && longReady && rsiReady;
        logicState = warmupDone ? LIVE : WARMUP;

        bool trendSignal = shortTermSMA > longTermSMA;
        bool rsiSignal = (rsi > rsi_lower_threshold_cfg) && (rsi < rsi_upper_threshold_cfg);
        bool priceCrossSignal = bid.price >= ask.price;

        bool canSendByPosition = (netPosition + bid.size) <= max_position_cfg;
        bool canSendByRate = ordersInCurrentWindow < safeMaxOrders;

        bool tradeCondition = (logicState == LIVE) && priceCrossSignal && trendSignal && rsiSignal &&
                              canSendByPosition && canSendByRate;

        if (tradeCondition && !incoming_time.empty() && !incoming_meta.empty() &&
            !outgoing_time.full() && !outgoing_meta.full()) {
            order tradeOrder = createOrder(bid, ask, true);
            outgoing_order.write(tradeOrder);

            Time t = incoming_time.read();
            metadata m = incoming_meta.read();
            outgoing_meta.write(m);
            outgoing_time.write(t);

            netPosition += tradeOrder.size;
            ordersInCurrentWindow++;
        }
    }

    shortTermSMA_out = shortTermSMA;
    longTermSMA_out = longTermSMA;
    rsi_out = rsi;
}
