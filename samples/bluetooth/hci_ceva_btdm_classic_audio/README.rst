.. zephyr:code-sample:: hci_ceva_btdm_classic_audio
   :name: OpenTitan CEVA BTDM Classic Audio
   :relevant-api: bluetooth

Overview
********

This sample builds Zephyr's Bluetooth Classic Hands-Free Audio Gateway
application for the OpenTitan CEVA BTDM HCI driver. It enables the CEVA BR/EDR
controller source set (``CFG_BT``), ACL links, RFCOMM/HFP, codec negotiation,
and SCO/eSCO controller capacity.

The application discovers nearby Hands-Free peers, creates the HFP service-level
connection, simulates a call, and drives the sample PCM/codec path used by the
upstream Zephyr HFP AG sample. It is the build and bring-up test for Classic
Bluetooth voice audio on this OpenTitan CEVA BTDM integration.

Status
******

The HFP AG application, Zephyr Classic host/profile configuration, and CEVA
BR/EDR controller source set build and link on the custom OpenTitan BTDM
bring-up target with 480 KiB SRAM. The sample overlay keeps upstream
``opentitan_earlgrey`` intact, but overrides ``ram0`` to ``0x78000`` bytes for
this custom silicon target.

The BT core register headers are generated from the CEVA
``RW-BT-CORE-REG.xls`` description and checked into the CEVA autogen overlay;
the Classic build does not use guessed register stubs.

Classic SCO/eSCO audio is configured for the CEVA controller PCM route. The
Zephyr port supplies CEVA NVDS defaults for ``PARAM_ID_SYNC_CONFIG`` and
``PARAM_ID_PCM_SETTINGS`` so old-style HCI setup/accept synchronous connection
commands select ``AUDIO_DATA_PATH_PCM`` for both supported SCO links. This
matches the pattern used by other Zephyr vendor integrations that route SCO to
controller PCM instead of exposing SCO payloads to the host stack.

Limitations
***********

* HFP AG over BR/EDR/RFCOMM/SCO is the implemented Classic Audio sample path.
* Build/link verification currently targets custom OpenTitan BTDM silicon with
  480 KiB SRAM. The upstream 128 KiB Earlgrey SRAM configuration is too small
  for the full CEVA BR/EDR + BLE/ISO controller and HFP sample image.
* End-to-end voice playback/capture still needs an OpenTitan board-level PCM
  contract. The CEVA RTL has PCM pins, but the current OpenTitan wrapper ties
  the PCM inputs to zero and leaves the PCM outputs internal. ``TODO(toto)``:
  promote those PCM pins to the SoC/board codec route, then validate HFP voice
  on hardware.
* A2DP music streaming requires the Zephyr ``libsbc`` west module. It is not
  present in the current workspace, so A2DP remains ``TODO(toto)`` for this
  checkout rather than being falsely reported as verified.

Building
********

.. code-block:: console

   pixi run ceva_hci_classic_audio_config
   pixi run ceva_hci_classic_audio_build
