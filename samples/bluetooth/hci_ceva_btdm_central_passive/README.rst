.. zephyr:code-sample:: hci_ceva_btdm_ble_audio_data
   :name: OpenTitan CEVA BTDM BLE Audio With Data Channel
   :relevant-api: bt_audio bluetooth bt_gatt

Overview
********

This sample enables the OpenTitan CEVA BTDM HCI driver, Zephyr BLE Audio host
roles, and the CEVA ISO over HCI controller path. At the same time it exposes a
small custom GATT service that acts as a BLE data channel:

* a notify characteristic sends a counter and uptime every second while a peer is
  connected and notifications are enabled;
* a write/write-without-response characteristic accepts peer data.

The point of the sample is to validate that BLE Audio/ISO configuration and a
normal BLE data path can coexist in one OpenTitan CEVA BTDM application image.

Build Status
************

This sample has been build-validated with ``pixi run
ceva_hci_ble_audio_data_config``. The image links against the CEVA BLE controller
source, CEVA ISO over HCI path, Zephyr BLE Audio host roles, and the custom GATT
data service in one firmware image.

The OpenTitan vphy/Verilator path uses the CEVA ``extrc`` RF shim. The BTIPT RF
driver expects a real BTIPT SPI radio controller and can block during RF
initialization when the simulated air interface is ``vphy_2wire``.

Limitations
***********

The sample enables BAP/CAP/PACS/ASCS and CEVA ISO over HCI, but it does not yet
encode or decode LC3 frames by itself. ``TODO(toto)``: add a board-specific audio
source/sink callback once the OpenTitan audio frontend and clocking contract are
available.

Building
********

.. code-block:: console

   pixi run ceva_hci_ble_audio_data_config
   pixi run ceva_hci_ble_audio_data_build
