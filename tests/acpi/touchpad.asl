// Laptop-style I2C HID devices for the boot test (make test-usb) and the unit
// tests (tests/unit/test_acpi_i2c.c): QEMU adds it with -acpitable. QEMU has no
// I2C controller, so exs finds the devices but cannot reach them.
// Rebuild touchpad.aml with: iasl -p tests/acpi/touchpad tests/acpi/touchpad.asl
DefinitionBlock ("", "SSDT", 2, "EXS", "TPD", 1) {
  External (\_SB.PCI0, DeviceObj)
  Scope (\_SB) {
    Device (I2C2) {
      Name (_HID, "INT3446")
      Name (_CRS, ResourceTemplate () { Memory32Fixed (ReadWrite, 0xFE028000, 0x00001000) })
    }
  }
  Scope (\_SB.PCI0) {
    Device (I2C1) {
      Name (_ADR, 0x00150001)
      Device (TPD0) {
        Name (_ADR, One)
        Name (_HID, "SYNA2393")
        Name (_CID, "PNP0C50")
        Name (_UID, One)
        Name (SBFB, ResourceTemplate () {
          I2cSerialBusV2 (0x002C, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.PCI0.I2C1", 0x00, ResourceConsumer, , Exclusive, )
        })
        Name (SBFI, ResourceTemplate () { Interrupt (ResourceConsumer, Level, ActiveLow, Exclusive, ,, ) { 0x0000005D } })
        Method (_CRS, 0, NotSerialized) { Return (ConcatenateResTemplate (SBFB, SBFI)) }
        Method (_DSM, 4, Serialized) {
          If ((Arg0 == ToUUID ("3cdff6f7-4267-4555-ad05-b30a3d8938de"))) {
            If ((Arg2 == Zero)) { If ((Arg1 == One)) { Return (Buffer (One) { 0x03 }) } }
            If ((Arg2 == One)) { Return (0x20) }
          }
          Return (Buffer (One) { 0x00 })
        }
        Method (_STA, 0) { Return (0x0F) }
      }
    }
    Device (I2C0) {
      Name (_ADR, 0x00150000)
      Device (TPD9) {
        Name (_HID, "XXXX0000")
        Name (_CID, "PNP0C50")
        Name (SBFB, ResourceTemplate () {
          I2cSerialBusV2 (0x0000, ControllerInitiated, 400000, AddressingMode7Bit, "NULL", 0x00, ResourceConsumer, , Exclusive, )
        })
      }
      Device (TPL1) {
        Name (_HID, "ELAN0501")
        Name (_CID, EisaId ("PNP0C50"))
        Method (_CRS, 0, Serialized) {
          Return (ResourceTemplate () {
            I2cSerialBusV2 (0x0015, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.PCI0.I2C0", 0x00, ResourceConsumer, , Exclusive, )
          })
        }
      }
      Device (TSC1) {
        Name (_HID, "ACPI0C50")
        Name (_CID, "XXXX0000")
        Method (_CRS, 0, Serialized) {
          Return (ResourceTemplate () {
            I2cSerialBusV2 (0x0010, ControllerInitiated, 1000000, AddressingMode7Bit, "\\_SB.PCI0.I2C0", 0x00, ResourceConsumer, , Exclusive, )
          })
        }
      }
      Device (CODC) {
        Name (_HID, "10EC5682")
        Name (RBUF, ResourceTemplate () {
          I2cSerialBusV2 (0x001A, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.PCI0.I2C0", 0x00, ResourceConsumer, , Exclusive, )
        })
      }
    }
  }
}
