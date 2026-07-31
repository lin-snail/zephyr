.. zephyr:code-sample:: bluetooth_hci_ceva_btdm
   :name: CEVA BTDM HCI bridge
   :relevant-api: bluetooth bt_hci

   Bring up the CEVA RivieraWaves BT5.2 controller on OpenTitan
   ``hw/ip/ceva_btdm`` and start LE advertising via Zephyr Host.

Overview
********

This sample exercises the in-process bridge between Zephyr's Bluetooth
Host and the CEVA controller wrapped by ``modules/hal_ceva_btdm`` and
``drivers/bluetooth/hci/hci_ceva_btdm.c``. On boot it:

1. Calls ``bt_enable()`` which opens the ``ceva_btdm`` HCI driver,
   triggers ``ceva_port_init()`` (EM map → ke_mem heaps → rwip_init →
   IRQ wiring → scheduler thread).
2. Starts an undirected, connectable LE advertising set named
   ``OT-CEVA`` so a phone can scan/connect.

Building
********

.. zephyr-app-commands::
   :zephyr-app: samples/bluetooth/hci_ceva_btdm
   :board: opentitan_earlgrey
   :goals: build

The board overlay (``boards/opentitan_earlgrey.overlay``) marks
``ceva_btdm0`` as ``okay`` and pins ``zephyr,bt-hci`` to it.

Additional pixi tasks are available from the Zephyr repository root:

.. code-block:: console

   pixi run ceva_hci_config
   pixi run ceva_hci_full_config
   pixi run ceva_hci_audio_config

``ceva_hci_audio_config`` builds the full CEVA controller plus
``overlay-iso.conf``. That overlay enables Host ISO central/peripheral,
broadcaster/synchronized receiver, BLE Audio, BAP unicast server/client,
broadcast source/sink/delegator/assistant, CAP, PACS/ASCS, and the CEVA
``CFG_ISOOHCI`` ISO-over-HCI controller data path used by standard BLE
Audio CIS/BIS SDUs.

Status
******

This sample defaults to ``CONFIG_BT_CEVA_BTDM_BRINGUP_LOOPBACK=y`` and
``CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY=y`` so it can validate Zephyr's
HCI-open path before CEVA's proprietary register-autogen headers are added.
Disable those two options once the full CEVA controller source set links.

The BLE Audio overlay validates the software build/link path for HCI ISO.
Board-level audio runtime still requires hardware validation of the
OpenTitan BTDM MMIO/IRQ/RF clocking and, for any PCM/I2S direct audio path,
a platform-specific PCM data-path implementation.
