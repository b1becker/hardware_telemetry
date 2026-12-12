# hardware_telemetry


to run on brian's device
ssh lime01@100.87.165.20


What needs to be done

Fix the systemd unit, which still points at /home/lime01/Desktop/Redfish-Interface-Emulator. Fix deploy.sh so it installs the unit, sets up the system UUID and checks nothing else is holding port 18080.