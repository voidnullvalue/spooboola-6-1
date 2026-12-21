# LedFx segment release for SPOOBOOLA

This patch targets LedFx 2.2.1 at commit
[e25a9b52](https://github.com/LedFx/LedFx/blob/e25a9b52f6d6503c2f4ff000414924ce8e110b66/ledfx/devices/__init__.py).
Apply it from the LedFx checkout and set `"send_black_on_segment_release": true`
in the `spooboola` DDP device's `config` object. The setting defaults to false.
The global `flush_on_deactivate` setting can stay as configured.

```sh
git apply /path/to/party-light-swd/integrations/ledfx/segment-release.patch
python /path/to/party-light-swd/integrations/ledfx/verify-segment-release.py .
```

The global setting in stock LedFx controls whether release clears the shared
buffer. Stock LedFx relies on a later render to send that buffer, so release of
the final virtual can close the device without sending black. With the device
option enabled, release clears the owned ranges and sends the shared frame
before LedFx checks whether to shut down the transport. Frame updates and
release use the same lock. The surviving highest-refresh active virtual
continues to drive transmission.

The regression check uses NumPy, the upstream lifecycle and DDP methods,
and a loopback UDP receiver. It checks each of the 11 installed pixel
positions with active peers and as the last active fixture. It also checks
three subsequent frames from a surviving virtual. It does not connect to
SPOOBOOLA hardware.
