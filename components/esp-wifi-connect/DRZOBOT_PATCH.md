# Drzobot patch

Copy of 78/esp-wifi-connect 4.0.0 with one addition: `WifiStation::ScanNearby()` /
`WifiManager::ScanNearby()` lists nearby networks while connected. The library would
otherwise treat that scan as its own and reconnect the robot. Search for "Drzobot patch".
