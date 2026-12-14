### Active Path: ###
The Controller or Managers enqueue messages into the Scheduler. The Scheduler waits for
the Bus to be free, then tells the Handler to send. The Handler coordinates with the
Request object to win arbitration before streaming bytes.

### Passive Path: ###
The Bus receives bytes from the wire. The BusHandler background thread picks them up and
feeds them into the Handler and Request state machines. When a full telegram is validated,
the Handler fires a callback that reaches the Controller and DeviceManager. 

### Bridge Path: ###
The ClientManager monitors network sockets. When a remote tool sends a byte,
it bypasses the Scheduler and attempts to request the bus via the Request tracker
immediately, mimicking a local master.

### Telegram Path: ###
A remote client connects to the Controller-owned `TelegramClient` listener
(default TCP port 3336) and submits one complete telegram per newline-delimited
hex line: `ZZ PB SB NN [Data]`. The listener validates the request and enqueues
it through `Controller::enqueue()`, so it uses the normal Scheduler and
arbitration path rather than injecting bytes onto the bus. The Controller
dispatches the matching `ProtocolInfo` by `session_id`; the listener returns one
newline-delimited JSON transaction result on the requesting socket. This is a
separate request/response interface, not a `ClientManager` byte-stream client.

### Priority and Preemption: ###
The Scheduler manages bus access using a priority queue; higher values are
scheduled first. Built-in traffic uses the shared `ebus::priority` levels:
`internal` 5, `send` 4, `schedule` 3, `scan` 2, and `fullscan` 1. Applications
may still pass custom priorities across the `uint8_t` range to
`Controller::enqueue()`.

### Data Path: ###
```
                                 [ User Application ]
                                          |
                                          v
                                 [ Controller (API) ]
                                          |
          +-------------------------------+--------------------------------+
          |                               |                                |
          v                               v                                v
  [ PollManager ]                 [ DeviceScanner ]                [ ClientManager ]
  (Recurring Jobs)                (Auto-Discovery)                  (Network Bridge)
          |                               |                                |
          +-------------------------------+--------------------------------+
                                          |
                                          v
                                   [  Scheduler  ]
                                   (Priority Queue)
                                          |
                                          v
                                   [   Handler   ] <--- [ TelegramCallback ]
                                   ( Protocol FSM )          (ErrorCallback)
                                          |
          +-------------------------------+--------------------------------+
          |                               |                                |
          v                               v                                v
    [ Sequence ]                    [  Request  ]                  [ TimingStats ]
   (CRC/Escaping)                   (Arbitration)                  (Metrics/Stats)
          |                               |                                ^
          +-------------------------------+--------------------------------+
                                          |
                                          v
                                 [ Bus Abstraction ]
                                /                 \
                     [ BusPosix (Linux) ]    [ BusEsp (ESP32) ]
                            |                         |
                     (/dev/ttyUSBx)            (UART Hardware)
```

The full-telegram socket path is distinct from the bridge path:

```text
TCP peer (:3336) <-> TelegramClient -> Controller::enqueue() -> Scheduler
      ^                                                        |
      +----- JSON result <-- session-correlated callback <-----+
```


---
*This project is licensed under the GPL-3.0-or-later.*
