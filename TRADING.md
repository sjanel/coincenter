# Trading

`coincenter` is able to serialize market data and deserialize it later on for future usage.

## Overview

Currently, these two sources of data are serializable into [protobuf](https://protobuf.dev/) objects:

- Market order books
- Public trades

## Configuration

### Compilation

By default, `coincenter` will be built with **protobuf** support (controlled by `cmake` flag `CCT_ENABLE_PROTO` that defaults to `ON`).

It will try to link to a known installation of **protobuf** if found on current system (oldest tested version is `v25`, make sure to use this version at least), otherwise it will download and compile it from sources.

### Serialization configuration

To be able to serialize market data on disk, make sure that you set the **marketDataSerialization** variable to `true` in `exchangeconfig.json` for the exchanges you would like to interact with.
See the [exchange configuration part](CONFIG.md#exchanges-options-description) for more information about how to configure it.

## Serialization of market data

The data will be organized by exchange, then market (asset pair, for instance `BTC-USD`), and finally dates (with directories from **year**, **month**, and finally **day** and files as **hours**).

All will be stored in `coincenter` data directory, under `serialized` sub folder.

Here is an example of the structure of files you will obtain:

```bash
data/serialized/<order-books|trades>/
├── binance
│   ├── BTC-EUR
│   │   └── 2024
│   │       └── 01
│   │           ├── 11
│   │           │   └── 22-00-00_22-59-59.binpb
│   │           ├── 12
│   │           │   ├── 08-00-00_08-59-59.binpb
│   │           │   ├── 09-00-00_09-59-59.binpb
│   │           │   └── 11-00-00_11-59-59.binpb
│   │           └── 14
│   │               ├── 07-00-00_07-59-59.binpb
│   │               └── 08-00-00_08-59-59.binpb
│   ├── ETH-USDT
│   │   └── 2024
│   │       ├── 01
│   │       │   ├── 09
│   │       │   │   ├── 08-00-00_08-59-59.binpb
│   │       │   │   ├── 09-00-00_09-59-59.binpb
│   │       │   │   ├── 10-00-00_10-59-59.binpb
│   │       │   │   ├── 11-00-00_11-59-59.binpb
├── huobi
│   ├── ADA-USDT
│   │   └── 2024
│   │       └── 02
│   │           └── 10
│   │               └── 16-00-00_16-59-59.binpb
│   ├── BTC-EUR
│   │   └── 2024
│   │       └── 01
│   │           ├── 11
│   │           │   └── 22-00-00_22-59-59.binpb
....
```

To retrieve market data, it's possible to either use multi-commands with both `orderbook` and `last-trades` commands stacked together, or you can use the more handy `market-data` option that is basically a combination of the two without the output by default (it has been created only for serialization purposes).

For instance, to retrieve continuously data and serialize them indefinitely, you can use the following command:

```bash
coincenter -r --repeat-time 2s --log warning \
       market-data btc-eur,binance \
       market-data eth-usdt,kucoin \
       market-data ada-usdt,huobi \
       market-data btc-eur,kraken
```

Note the usage of the `-r` (repeat option) to keep querying the data as long as you leave `coincenter` up. It's a good idea to also limit the number of logs with setting console log level to `warning` but not mandatory.

With this command running for an extended period of time, you should obtain a list of files like in the above example.

Stacking `market-data` commands together with different exchanges (like in the above example) will allow `coincenter` to perform the queries in parallel, ensuring optimal frequency of data updates. This optimization may be implemented for other commands in the future, but it's currently supported only for `market-data`.

If the queries of an exchange fail (network issue, invalid data...), the error is logged and the missing data is simply not stored for this turn. Other exchanges are not impacted, and the command is not stopped. Order books that do not have at least one bid and one ask are considered as invalid, and are not stored.

### Graceful shutdown

Data is flushed on the disk at regular intervals (around 10 minutes). If you wish to restart / shutdown `coincenter` with an infinite `repeat` command to store continuously market data, you can send `SIGINT` or `SIGTERM` so that `coincenter` can gracefully stop after current request and flush its remaining data on disk before shutdown.

## Replaying historic market data

Of course, serialization is useful only if we re-use the data one day. Being **protobuf**, not only `coincenter` could read them, but also other tools, but `coincenter` is also able to read this data.

Locate the `.proto` files in order and feed them to the external tool in case you want to use another program to read the data. Data is stored in hours in streaming mode (see documentation [here](https://protobuf.dev/programming-guides/techniques/#streaming)), and written in compressed format.

If you want to use a third-party tool to read this data, locate the `.proto` files in the `src` directory for your external program to be able to deserialize the `.binpb` files.

We will focus here on `coincenter` features concerning this data.

### Experimental - Testing trading algorithms

`coincenter` embeds a trading simulator engine that is able to be used for any custom trading algorithm that would derive from the interface.

This trading simulator will read chunks of historic data stored in **protobuf** and inject them in trading algorithms.

Trading algorithms always receive an order book with at least one bid and one ask: other ones are ignored by the engine. In live mode (`auto-trade` command), when the order book of a market cannot be retrieved or is invalid, the error is logged and the turn is skipped for this market only. The state of the engine (available amounts, opened orders...) is kept, and the market is queried again after its `repeatTime`.

Locate the `AbstractMarketTrader` class and derive it - you need to return a `TraderCommand` for each market order book and a list of last public trades that occurred at this specific point of time.

An algorithm should not rely on its previous commands to know its position, because a command does not always lead to an order: it may be rejected by the exchange, or cancelled before any match. Use `marketTraderEngineState().lastOrderSide()` instead, which returns the side of the last order that is still opened or that has been matched, even partially.

#### Simulated orders

An order is immediately matched with the order book if its price allows it. Its remaining part stays opened, and is matched later **at its own price** when a new order book reaches it, with the maker fee. The whole volume available in the order book at this price is considered as matched, and the order books are not impacted by the simulated orders, so the results are optimistic for large amounts.

#### Order books history

If your algorithm uses past order books (`MarketDataView::pastMarketOrderBooks`), override `AbstractMarketTrader::historyDuration` to return the duration of history that it needs. By default, only the current order book is available.

The history is the same in replay and in live mode (`auto-trade` command). It is not persisted: it starts empty at each launch of `coincenter`, and restarts from scratch after a hole in the data that is longer than its duration. The algorithms below do not trade until their history is complete:

| Algorithm                                   | Warm-up duration |
| ------------------------------------------- | ---------------- |
| `bollinger`                                 | 1 hour           |
| `rsi-fast`                                  | 1 hour 15 min    |
| `ma-crossover`, `mean-reversion-aggressive` | 2 hours          |
| `rsi`                                       | 3 hours 45 min   |
| `mean-reversion`                            | 4 hours          |
| `mean-reversion-conservative`               | 8 hours          |
| `trend-medium`                              | 24 hours         |
| `trend-slow`                                | 48 hours         |

## Live trading

The `auto-trade` command launches trading algorithms on live market data. It takes the path of a json file as argument, see [this example](data/static/auto-trade-example.json):

```bash
coincenter auto-trade auto-trade.json
```

**By default, orders are only simulated**, with the same engine as the replay: nothing is sent to your accounts. Real orders should be explicitly requested, see [below](#real-orders).

### Live configuration

Markets are listed by exchange, with the following fields:

| Name               | Example                                      | Description                                                                                    |
| ------------------ | -------------------------------------------- | ---------------------------------------------------------------------------------------------- |
| `accounts`         | `["user1", "user2"]`                         | Key names of the accounts on this exchange. Optional when simulated without any percentage     |
| `algorithmName`    | `"mean-reversion"`                           | Name of the trading algorithm                                                                  |
| `repeatTime`       | `"5s"`                                       | Minimum time between two queries of this market                                                |
| `baseStartAmount`  | `"0.5BTC"`                                   | Amount of the base currency of the market available at the start, absolute or as a percentage  |
| `quoteStartAmount` | `"50%EUR"`                                   | Amount of the quote currency of the market available at the start, absolute or as a percentage |
| `stopCriteria`     | `[{"type": "protectLoss", "value": "-30%"}]` | Conditions that end the trading of this market, see [below](#stop-criteria). None by default   |
| `tradeMode`        | `"real"`                                     | `"simulation"` (default), or `"real"` to place [real orders](#real-orders) on the accounts     |

Each market has its own query frequency. However, markets of a same exchange are queried one by one, so the effective time between two queries can be larger than `repeatTime` if there are many of them.

A start amount percentage (between 0 and 100, may be a decimal number) is relative to the total available amount of the `accounts` of the market. It is computed only once at the start of the command, which queries the balance of the accounts for this. Each market is computed independently: if several markets share a same account and currency, make sure that the sum of their percentages does not exceed 100 %.

The command stops immediately with an error if:

- a start amount is not in the corresponding currency of the market, or is a percentage and there is no key for one of the accounts
- a stop criterion is invalid
- an exchange is disabled in the configuration, or has no valid key among the configured ones

### Stop criteria

| Type           | Example  | The trading of the market ends when...                                                                        |
| -------------- | -------- | ------------------------------------------------------------------------------------------------------------- |
| `duration`     | `"4h"`   | this time has elapsed since the start of the command                                                          |
| `protectLoss`  | `"-30%"` | the loss reaches this percentage of the value of the start amounts. Should be a negative integer percentage   |
| `secureProfit` | `"80%"`  | the profit reaches this percentage of the value of the start amounts. Should be a positive integer percentage |

The profit and loss is checked for each new order book, before calling the algorithm. It is the same as the one displayed in the results: the difference of quote amount, plus the difference of base amount converted at market price. So the evolution of the price of your start base amount alone is not a profit nor a loss, only the trades are taken into account. The value of the start amounts is computed once, with the first order book.

When the trading of a market ends, its opened orders are always cancelled. Then:

- for `protectLoss` and `secureProfit`, the base amount **bought by the algorithm** is sold at market price, in as many orders as needed if the order book is too small. The start base amount is never sold, and it is not bought back if the algorithm sold it. If an order is rejected, another one is placed at the next turn: the engine only gives up, with an error log, after 20 successive orders without any match (the remaining amount may be lower than the minimum one of the exchange for instance).
- for `duration`, or if the command is interrupted, nothing is sold. However, if `duration` is reached while the bought amount is being sold because of another criterion, the market ends only once this is finished.

If the opened orders of a market cannot be cancelled, the cancel is retried regularly while the other markets continue to be traded.

`protectLoss` is not a guarantee: the price may have already dropped further at the next query of the market, and a market order has fees and may be matched at a worse price than expected.

Other markets are not impacted. The command ends when there are no more markets to trade. Trading is never started again after that: option `--repeat` and the commands that follow `auto-trade` are ignored.

### Real orders

**Experimental, use at your own risk**: algorithms may lose money, and real orders are only covered by tests with mocked exchanges so far. Start with a simulation, then with small amounts.

With `"tradeMode": "real"`, the orders of the algorithm are placed on the `accounts` of the market:

- The start amounts are the maximum amounts that the algorithm can trade (in addition to what it earns). They are reserved in the available balance of the accounts at the start, from the largest one to the smallest one. The command stops immediately with an error if they are not available, also when several markets share the same accounts.
- An order is split between several accounts if none of them has enough available amount.
- `maker` and `nibble` orders are limit orders, `taker` orders are market orders.
- Matched amounts and fees are the ones returned by the exchange, at each turn, also for the orders that are only partially matched. Fees paid with another currency than the ones of the market (`BNB` or `KCS` for instance) are not taken into account in the profit and loss.
- Some exchanges only register the cancel request of an order: its final matched amounts are retrieved once the exchange confirms that the order is closed. If it is still opened after about 1.5 second, the order is considered as not cancelled.
- If the query that places an order fails, the order may have been placed nevertheless. Its amount is then locked, and the order is searched among the recent orders of the account on this market, with the same side, a similar volume and price, and placed at the same time. Its amount is released if it is still not found after 10 seconds.
- If the status of an order cannot be retrieved, it is considered as still opened, and queried again at the next turn.

While the command is running, do not place nor cancel orders manually on the same market and account, and do not withdraw the amounts reserved by the algorithm.

Option `--sim` simulates the orders of all markets whatever their `tradeMode`, which is useful to check a configuration:

```bash
coincenter auto-trade auto-trade.json --sim
```

### Output and shutdown

Each placed, matched and cancelled order is logged with the `info` level, with its algorithm, market and exchange. Simulated ones are explicitly marked as such.

To stop the command, send `SIGINT` (Ctrl+C) or `SIGTERM` and wait for the end of the program: opened orders are cancelled, with several attempts if needed. Orders that could not be cancelled are logged as errors, check them manually. **A second signal kills the program immediately, and may leave opened orders on the exchange**. The same applies if it crashes or is killed. Only Kraken and Kucoin then cancel these orders automatically, 24 hours after their placement.

The results are then printed, in the same format as for the replay: start amounts, profit / loss, and matched orders of each market. Add `AutoTrade` to `log.activityTracking.commandTypes` to store them in the [activity history](README.md#activity-history) (if all markets are simulated, only when `withSimulatedCommands` is `true`).

TODO: extend this documentation.
