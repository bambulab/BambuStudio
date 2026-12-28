# Check a sliced X2D plate from the Windows CLI

Use a trusted, single-plate file sliced in Bambu Studio for an X2D with a
textured PEI plate and two standard 0.4 mm hotends. This first version supports
one PLA Basic filament on the main nozzle and a slot in AMS A.

    bambu-studio.exe --print "part.gcode.3mf" --printer "My X2D" --ams-slot A3

The default is an offline check. It reads the file and shows the requested
printer, material, colour, nozzle and slot. The slot comes from the command
line. The check cannot see the loaded spool or the physical bed.

Before using a live printer, check the file in Preview, the bed surface and
clearance, both nozzle sizes, and the filament in the selected slot.
Adding `--confirm-print` requests one cloud submission. This needs a compatible
network plugin and a signed-in account. The plugin can reject custom builds.
If submission is uncertain, check the printer before retrying.

## Check cloud sign-in

Run `bambu-studio.exe --check-cloud` on its own to check whether the plugin
can read the account's printer list. It does not start a print. If the service
returns HTTP 401, sign in again in Studio before repeating the check.

## Offline test

Build the `cli_print_test` target with tests enabled. Pass a supported sliced
file followed by any files that should be rejected. The test uses a fake
network agent and has no printer connection.

    cli_print_test.exe part.gcode.3mf wrong-bed.gcode.3mf unsliced.stl

## Read the selected dual-nozzle printer's temperatures

Start the updated Windows build with STUDIO_CLI_TEMPERATURES=1 in its process
environment. Run the same executable with the running Studio process ID.

    bambu-studio.exe --temperatures PID

The command reads the latest status report from local shared memory. It exits
with an error if the feed is unavailable or older than 15 seconds. The result
includes the Studio process ID, report number, age in milliseconds and four
temperatures in Celsius. It never connects to the printer itself.

## Chamber light on Windows

Start the updated Studio build with STUDIO_CLI_TEMPERATURES=1 and set
STUDIO_CLI_LIGHT_PRINTER to the exact name of the X2D you want to control.
Use the running Studio process ID in each command.

    bambu-studio.exe --light-on PID
    bambu-studio.exe --light-off PID
    bambu-studio.exe --temperatures PID

The light commands check the selected printer and wait for a matching status
report. The temperature command also reports the light state. If a request
times out, read the state again before retrying.

## Check a plate against the running Studio connection

Start the updated Studio build with the temperature feed enabled. Set
STUDIO_CLI_LIGHT_PRINTER to the selected X2D name, STUDIO_CLI_PLATE to the
absolute path of the sliced file and STUDIO_CLI_AMS_SLOT to the intended slot.

    bambu-studio.exe --print "part.gcode.3mf" --printer "My X2D" --ams-slot A3 --studio-pid 1234

The running process checks its next printer report and validates the slice.
It rejects a different file, printer or slot. The report includes the nozzle
sizes, AMS routing, material and colour. A remaining weight check runs when
the printer reports grams. The operator must check the physical plate and
clearance. A dry run cannot verify permission to submit a print.

Submission through this connection requires both STUDIO_CLI_ALLOW_PRINT=1
at host startup and an explicit --confirm-print. The host permits one
submission attempt. If the outcome is uncertain, check the printer first.
