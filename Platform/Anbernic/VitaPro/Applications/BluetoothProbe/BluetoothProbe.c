// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/GpioLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/Smbios.h>
#include <Soc.h>

#define VITA_UART6_BASE  0x2AD90000UL
#define BT_UART_DATA        0x00
#define BT_UART_IER_DLH     0x04
#define BT_UART_FCR         0x08
#define BT_UART_LCR         0x0C
#define BT_UART_MCR         0x10
#define BT_UART_LSR         0x14
#define BT_UART_DLAB        BIT7
#define BT_UART_LCR_8E1     (BIT0 | BIT1 | BIT3 | BIT4)
#define BT_UART_LSR_RX      BIT0
#define BT_UART_LSR_TX      BIT5
#define BT_UART_LSR_ERRORS  (BIT1 | BIT2 | BIT3 | BIT4 | BIT7)

#define H5_DELIMITER    0xC0
#define H5_ESCAPE       0xDB
#define H5_LINK         0x0F
#define H5_COMMAND      0x01
#define H5_EVENT        0x04
#define H5_CRC          BIT6
#define H5_RELIABLE     BIT7
#define H5_HEADER_SIZE  4
#define H5_MAX_REPLY    32

typedef struct {
  UINT8      Data[H5_HEADER_SIZE + H5_MAX_REPLY];
  UINTN      Length;
  UINTN      Bytes;
  UINT32     UartErrors;
  BOOLEAN    InFrame;
  BOOLEAN    Escaped;
} H5_RECEIVER;

STATIC CONST UINT8  mSync[]        = { 0x01, 0x7E };
STATIC CONST UINT8  mSyncReply[]   = { 0x02, 0x7D };
STATIC CONST UINT8  mConfig[]      = { 0x03, 0xFC, 0x01 }; // One packet, no CRC or XON/XOFF.
STATIC CONST UINT8  mConfigReply[] = { 0x04, 0x7B };
STATIC CONST UINT8  mVersion[]     = { 0x01, 0x10, 0x00 }; // HCI Read Local Version Information.

STATIC
BOOLEAN
IsVitaPro (
  VOID
  )
{
  EFI_SMBIOS_PROTOCOL        *Smbios;
  EFI_SMBIOS_HANDLE          Handle;
  EFI_SMBIOS_TYPE            Type;
  EFI_SMBIOS_TABLE_HEADER    *Record;
  CONST SMBIOS_TABLE_TYPE1   *System;
  CONST CHAR8                *Product;
  UINTN                      Index;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios))) {
    return FALSE;
  }

  Handle = SMBIOS_HANDLE_PI_RESERVED;
  Type   = EFI_SMBIOS_TYPE_SYSTEM_INFORMATION;
  if (EFI_ERROR (Smbios->GetNext (Smbios, &Handle, &Type, &Record, NULL)) ||
      (Record->Length <= OFFSET_OF (SMBIOS_TABLE_TYPE1, ProductName)))
  {
    return FALSE;
  }

  System = (CONST SMBIOS_TABLE_TYPE1 *)Record;
  if (System->ProductName == 0) {
    return FALSE;
  }

  Product = (CONST CHAR8 *)Record + Record->Length;
  for (Index = 1; Index < System->ProductName; Index++) {
    if (*Product == '\0') {
      return FALSE;
    }

    Product += AsciiStrSize (Product);
  }

  return AsciiStrCmp (Product, "RG Vita Pro") == 0;
}

STATIC
VOID
RadioPower (
  IN BOOLEAN  Enabled
  )
{
  GpioPinWrite (2, GPIO_PIN_PB5, Enabled);
  GpioPinWrite (2, GPIO_PIN_PB6, Enabled);
}

STATIC
VOID
PrepareRadio (
  VOID
  )
{
  // UART6 at 24 MHz, using the Vita Pro's UART6 M1 pinmux.
  MmioWrite32 (CRU_CLKSEL_CON (65), (0x7FFU << 16) | (3U << 8));
  MmioWrite32 (CRU_CLKGATE_CON (13), BIT15 << 16);
  MmioWrite32 (CRU_CLKGATE_CON (15), BIT2 << 16);
  MmioWrite32 (CRU_SOFTRST_CON (13), BIT15 << 16);
  MmioWrite32 (CRU_SOFTRST_CON (15), BIT2 << 16);

  GpioPinSetFunction (2, GPIO_PIN_PD2, 9);
  GpioPinSetFunction (2, GPIO_PIN_PD3, 9);
  GpioPinSetFunction (2, GPIO_PIN_PD4, 9);
  GpioPinSetFunction (2, GPIO_PIN_PD5, 9);
  GpioPinSetPull (2, GPIO_PIN_PD2, GPIO_PIN_PULL_UP);
  GpioPinSetPull (2, GPIO_PIN_PD3, GPIO_PIN_PULL_UP);
  GpioPinSetPull (2, GPIO_PIN_PD4, GPIO_PIN_PULL_NONE);
  GpioPinSetPull (2, GPIO_PIN_PD5, GPIO_PIN_PULL_NONE);

  // Use the mainline board wiring. The diagnostic leaves both signals low
  // when it exits, with no firmware loaded into the radio.
  RadioPower (FALSE);
  GpioPinSetDirection (2, GPIO_PIN_PB5, GPIO_PIN_OUTPUT);
  GpioPinSetDirection (2, GPIO_PIN_PB6, GPIO_PIN_OUTPUT);
  GpioPinSetFunction (2, GPIO_PIN_PB5, 0);
  GpioPinSetFunction (2, GPIO_PIN_PB6, 0);
  GpioPinSetFunction (2, GPIO_PIN_PC1, 0);
  GpioPinSetDirection (2, GPIO_PIN_PC1, GPIO_PIN_INPUT);
  GpioPinSetPull (2, GPIO_PIN_PC1, GPIO_PIN_PULL_UP);

  MicroSecondDelay (100000);
  // Realtek H5 boot ROM starts at 115200 baud, even parity, no RTS/CTS.
  // 24 MHz / (16 * 13) = 115385 baud.
  MmioWrite32 (VITA_UART6_BASE + BT_UART_LCR, BT_UART_LCR_8E1);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_IER_DLH, 0);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_MCR, 0);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_LCR, BT_UART_DLAB | BT_UART_LCR_8E1);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_DATA, 13);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_IER_DLH, 0);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_LCR, BT_UART_LCR_8E1);
  MmioWrite32 (VITA_UART6_BASE + BT_UART_FCR, BIT0 | BIT1 | BIT2);
  RadioPower (TRUE);
  MicroSecondDelay (500000);
}

STATIC
BOOLEAN
WriteByte (
  IN UINT8  Value
  )
{
  UINTN  Poll;

  for (Poll = 0; Poll < 100; Poll++) {
    if ((MmioRead32 (VITA_UART6_BASE + BT_UART_LSR) & BT_UART_LSR_TX) != 0) {
      MmioWrite32 (VITA_UART6_BASE + BT_UART_DATA, Value);
      return TRUE;
    }

    MicroSecondDelay (100);
  }

  return FALSE;
}

STATIC
BOOLEAN
SendFrame (
  IN UINT8        Flags,
  IN UINT8        Type,
  IN CONST UINT8  *Payload OPTIONAL,
  IN UINTN        Length
  )
{
  UINT8  Header[H5_HEADER_SIZE];
  UINT8  Byte;
  UINTN  Index;

  Header[0] = Flags;
  Header[1] = (UINT8)((Length << 4) | Type);
  Header[2] = (UINT8)(Length >> 4);
  Header[3] = (UINT8)~(Header[0] + Header[1] + Header[2]);
  if (!WriteByte (H5_DELIMITER)) {
    return FALSE;
  }

  for (Index = 0; Index < sizeof (Header) + Length; Index++) {
    Byte = (Index < sizeof (Header)) ? Header[Index] : Payload[Index - sizeof (Header)];
    if ((Byte == H5_DELIMITER) || (Byte == H5_ESCAPE)) {
      if (!WriteByte (H5_ESCAPE)) {
        return FALSE;
      }

      Byte = (Byte == H5_DELIMITER) ? 0xDC : 0xDD;
    }

    if (!WriteByte (Byte)) {
      return FALSE;
    }
  }

  return WriteByte (H5_DELIMITER);
}

STATIC
BOOLEAN
ReceiveByte (
  IN OUT H5_RECEIVER  *Receiver,
  IN     UINT8        Byte
  )
{
  UINTN    PayloadLength;
  BOOLEAN  Valid;

  if (Byte == H5_DELIMITER) {
    Valid = Receiver->InFrame && !Receiver->Escaped && (Receiver->Length >= H5_HEADER_SIZE);
    if (Valid) {
      PayloadLength = (Receiver->Data[1] >> 4) | (Receiver->Data[2] << 4);
      Valid = ((Receiver->Data[0] & H5_CRC) == 0) &&
              (Receiver->Length == PayloadLength + H5_HEADER_SIZE) &&
              ((UINT8)(Receiver->Data[0] + Receiver->Data[1] +
                       Receiver->Data[2] + Receiver->Data[3]) == 0xFF);
    }

    Receiver->Length  = 0;
    Receiver->InFrame = TRUE;
    Receiver->Escaped = FALSE;
    return Valid;
  }

  if (!Receiver->InFrame) {
    return FALSE;
  }

  if (Receiver->Escaped) {
    Receiver->Escaped = FALSE;
    if ((Byte != 0xDC) && (Byte != 0xDD)) {
      Receiver->InFrame = FALSE;
      return FALSE;
    }

    Byte = (Byte == 0xDC) ? H5_DELIMITER : H5_ESCAPE;
  } else if (Byte == H5_ESCAPE) {
    Receiver->Escaped = TRUE;
    return FALSE;
  }

  if (Receiver->Length == sizeof (Receiver->Data)) {
    Receiver->InFrame = FALSE;
    return FALSE;
  }

  Receiver->Data[Receiver->Length++] = Byte;
  return FALSE;
}

STATIC
EFI_STATUS
Exchange (
  IN OUT H5_RECEIVER  *Receiver,
  IN     UINT8        Flags,
  IN     UINT8        Type,
  IN     CONST UINT8  *Request,
  IN     UINTN        RequestLength,
  IN     CONST UINT8  *Reply,
  IN     UINTN        ReplyLength
  )
{
  UINTN   Attempt;
  UINTN   Poll;
  UINT32  Lsr;
  UINTN   Length;
  UINT8   PacketType;
  UINT8   Byte;

  for (Attempt = 0; Attempt < 8; Attempt++) {
    if (!SendFrame (Flags, Type, Request, RequestLength)) {
      return EFI_DEVICE_ERROR;
    }

    for (Poll = 0; Poll < 1000; Poll++) {
      Lsr = MmioRead32 (VITA_UART6_BASE + BT_UART_LSR);
      Receiver->UartErrors |= Lsr & BT_UART_LSR_ERRORS;
      if ((Lsr & BT_UART_LSR_RX) == 0) {
        MicroSecondDelay (100);
        continue;
      }

      Byte = (UINT8)MmioRead32 (VITA_UART6_BASE + BT_UART_DATA);
      Receiver->Bytes++;
      if ((Lsr & (BIT1 | BIT2 | BIT3 | BIT4)) != 0) {
        Receiver->InFrame = FALSE;
        continue;
      }

      if (!ReceiveByte (Receiver, Byte)) {
        continue;
      }

      PacketType = Receiver->Data[1] & 0x0F;
      Length = (Receiver->Data[1] >> 4) | (Receiver->Data[2] << 4);
      if ((PacketType == H5_LINK) && (Length >= 2)) {
        if (CompareMem (Receiver->Data + H5_HEADER_SIZE, mSync, sizeof (mSync)) == 0) {
          SendFrame (0, H5_LINK, mSyncReply, sizeof (mSyncReply));
        } else if (CompareMem (Receiver->Data + H5_HEADER_SIZE, mConfig, 2) == 0) {
          SendFrame (0, H5_LINK, mConfigReply, sizeof (mConfigReply));
        }
      }

      // The HCI response starts with command complete, a parameter length,
      // command credits and the echoed opcode. The link reply has its own type.
      if ((Type == H5_LINK) && (PacketType == H5_LINK) && (Length >= ReplyLength) &&
          (CompareMem (Receiver->Data + H5_HEADER_SIZE, Reply, ReplyLength) == 0))
      {
        return EFI_SUCCESS;
      }

      if ((Type == H5_COMMAND) && (PacketType == H5_EVENT) && (Length == 14) &&
          (Receiver->Data[H5_HEADER_SIZE] == 0x0E) &&
          (Receiver->Data[H5_HEADER_SIZE + 1] == 12) &&
          (CompareMem (Receiver->Data + H5_HEADER_SIZE + 3, Request, 2) == 0))
      {
        if ((Receiver->Data[0] & H5_RELIABLE) != 0) {
          SendFrame ((UINT8)(((Receiver->Data[0] + 1) & 7) << 3), 0, NULL, 0);
        }

        return EFI_SUCCESS;
      }
    }
  }

  return EFI_TIMEOUT;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  H5_RECEIVER  Receiver = { 0 };
  EFI_STATUS   Status;
  UINT8        *Event;
  CONST CHAR16  *Phase;
  EFI_EVENT      Events[2];
  UINTN          Choice;

  if (!IsVitaPro ()) {
    Print (L"VitaBluetoothProbe requires RG Vita Pro firmware.\r\n");
    return EFI_UNSUPPORTED;
  }

  Print (L"Probing the Bluetooth radio on UART6 (115200, 8E1)...\r\n");
  PrepareRadio ();
  Phase = L"H5 SYNC";
  Status = Exchange (&Receiver, 0, H5_LINK, mSync, sizeof (mSync), mSyncReply, sizeof (mSyncReply));
  if (!EFI_ERROR (Status)) {
    Phase = L"H5 CONFIG";
    Status = Exchange (&Receiver, 0, H5_LINK, mConfig, sizeof (mConfig), mConfigReply, sizeof (mConfigReply));
  }

  if (!EFI_ERROR (Status)) {
    Phase = L"HCI Read Local Version Information";
    Status = Exchange (&Receiver, H5_RELIABLE, H5_COMMAND, mVersion, sizeof (mVersion), NULL, 0);
  }

  if (EFI_ERROR (Status)) {
    Print (L"%s failed with %r.\r\n", Phase, Status);
  } else {
    Event = Receiver.Data + H5_HEADER_SIZE;
    if (Event[5] == 0) {
      Print (L"HCI version 0x%02x, revision 0x%04x; LMP version 0x%02x, subversion 0x%04x\r\n",
             Event[6], Event[7] | (Event[8] << 8), Event[9], Event[12] | (Event[13] << 8));
      Print (L"Manufacturer 0x%04x\r\n", Event[10] | (Event[11] << 8));
    } else {
      Print (L"Read Local Version Information returned HCI status 0x%02x.\r\n", Event[5]);
      Status = EFI_DEVICE_ERROR;
    }
  }

  Print (L"UART RX bytes %u, line errors 0x%02x, HOST_WAKE %u\r\n",
         Receiver.Bytes, Receiver.UartErrors, GpioPinReadActual (2, GPIO_PIN_PC1));
  RadioPower (FALSE);
  if (!EFI_ERROR (gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &Events[0]))) {
    if (!EFI_ERROR (gBS->SetTimer (Events[0], TimerRelative, 300000000ULL))) {
      Print (L"Photograph this screen, or press a key to exit.\r\n");
      Events[1] = SystemTable->ConIn != NULL ? SystemTable->ConIn->WaitForKey : NULL;
      gBS->WaitForEvent ((Events[1] != NULL) ? 2 : 1, Events, &Choice);
    }

    gBS->CloseEvent (Events[0]);
  }

  return Status;
}
