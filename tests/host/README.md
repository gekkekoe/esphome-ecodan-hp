# Host tests

Plain C++ checks that run on a PC, not on the ESP32.

`slave_set_roundtrip.cpp` builds every SET frame the way `components/ecodan/commands.cpp` encodes it, decodes it with `components/ecodan/slave_set.h`, and checks the result, plus the reject cases (bad lengths, out-of-range values, unknown flags):

```
c++ -std=c++17 -Wall -Wextra -I components/ecodan tests/host/slave_set_roundtrip.cpp -o /tmp/rt && /tmp/rt
```

The encoders are transcribed into the test, so a change to `commands.cpp` needs the test updated too.
