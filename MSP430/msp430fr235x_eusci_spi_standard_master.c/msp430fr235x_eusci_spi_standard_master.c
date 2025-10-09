// MSP430FR2355 – UCB0 SPI 4-wire master + ADC free-run on P1.7 (A7)
//
// Buttons / actions:
//   • S1 = P4.1 (active-low): toggle RED LED (P1.0) and send "Hello World\n"
//   • S2 = P2.3 (active-low): toggle GREEN LED (P6.6) and send latest ADC reading
//                             as ASCII decimal with zero-padding: "ADC=dddd\n"
//                             (dddd = 0000..4095)
//
// SPI (UCB0):
//   • CLK  = P1.1 (UCB0CLK)
//   • MOSI = P1.2 (UCB0SIMO)
//   • MISO = P1.3 (UCB0SOMI)
//   • CS   = P2.4 (GPIO; active-low, driven by software)
//   • Mode 2 timing: CPOL=1 (idle high), CPHA=0 (sample on first falling edge)
//
// ADC:
//   • Channel = A7 on P1.7
//   • Mode    = repeat single-channel, free-running; ADC ISR copies ADCMEM0
//               to 'adc_latest' continuously
//   • Message builder emits zero-padded 4-digit decimal ("ADC=0060\n")
//
// Notes:
//   • WaveForms SPI decoder settings to read frames: Active=Low, Sample=Falling.
//   • The helper u16_to_hex4() remains for reference but is not used (we send
//     decimal now).

#include <msp430.h>
#include <stdint.h>

// ---------- LEDs ----------
#define LED_RED_DIR   P1DIR
#define LED_RED_OUT   P1OUT
#define LED_RED_PIN   BIT0

#define LED_GRN_DIR   P6DIR
#define LED_GRN_OUT   P6OUT
#define LED_GRN_PIN   BIT6

// ---------- SPI CS / RST ----------
#define SLAVE_CS_DIR  P2DIR
#define SLAVE_CS_OUT  P2OUT
#define SLAVE_CS_PIN  BIT4

#define SLAVE_RST_DIR P2DIR
#define SLAVE_RST_OUT P2OUT
#define SLAVE_RST_PIN BIT5

// ---------- Buttons ----------
/* S1 = P4.1 (active-low) */
#define S1_DIR   P4DIR
#define S1_OUT   P4OUT
#define S1_IN    P4IN
#define S1_REN   P4REN
#define S1_IES   P4IES
#define S1_IE    P4IE
#define S1_IFG   P4IFG
#define S1_PIN   BIT1

/* S2 = P2.3 (active-low) */
#define S2_DIR   P2DIR
#define S2_OUT   P2OUT
#define S2_IN    P2IN
#define S2_REN   P2REN
#define S2_IES   P2IES
#define S2_IE    P2IE
#define S2_IFG   P2IFG
#define S2_PIN   BIT3

// ---------- App data ----------
#define DUMMY 0xFF

#define HELLO_LEN   12
static uint8_t HelloMsg[HELLO_LEN] = "Hello World\n";

// ADC reporting buffer: we now build "ADC=dddd\n" (9 bytes total)
#define ADCMSG_LEN  9
static uint8_t ADCMsg[ADCMSG_LEN] = "ADC=0000\n";

typedef enum { IDLE_MODE, TX_REG_ADDRESS_MODE, RX_REG_ADDRESS_MODE,
               TX_DATA_MODE, RX_DATA_MODE, TIMEOUT_MODE } SPI_Mode;
static volatile SPI_Mode MasterMode = IDLE_MODE;

#define MAX_BUFFER_SIZE 20
static volatile uint8_t TransmitBuffer[MAX_BUFFER_SIZE];
static volatile uint8_t ReceiveBuffer[MAX_BUFFER_SIZE];
static volatile uint8_t TXByteCtr, RXByteCtr, TransmitIndex, ReceiveIndex;
static volatile uint8_t TransmitRegAddr;

/* Which action woke us? */
typedef enum { ACT_NONE=0, ACT_S1_HELLO, ACT_S2_SENDADC } action_t;
static volatile action_t pending_action = ACT_NONE;

/* Latest ADC sample (A7 on P1.7), updated in ADC ISR */
static volatile uint16_t adc_latest = 0;

// ---------- Helpers ----------
static inline void SendUCB0Data(uint8_t v){ while(!(UCB0IFG & UCTXIFG)); UCB0TXBUF = v; }
static void CopyArray(const uint8_t *s, uint8_t *d, uint8_t n){
    uint8_t i; for(i=0;i<n;i++) d[i]=s[i];
}

// Build "ADC=dddd\n" with zero-padded 4-digit decimal; returns length (9)
static uint8_t build_adc_msg_dec(uint16_t v, uint8_t *out)
{
    out[0]='A'; out[1]='D'; out[2]='C'; out[3]='=';
    out[4] = (uint8_t)('0' + ((v / 1000) % 10));
    out[5] = (uint8_t)('0' + ((v / 100)  % 10));
    out[6] = (uint8_t)('0' + ((v / 10)   % 10));
    out[7] = (uint8_t)('0' + ( v         % 10));
    out[8] = '\n';
    return 9;
}

static SPI_Mode SPI_Master_WriteReg(uint8_t reg_addr, uint8_t *buf, uint8_t len){
    MasterMode = TX_REG_ADDRESS_MODE;
    TransmitRegAddr = reg_addr;                // command/tag byte (e.g., 0xA5/0xB6)
    CopyArray(buf, (uint8_t*)TransmitBuffer, len);
    TXByteCtr = len; RXByteCtr = 0; TransmitIndex = 0; ReceiveIndex = 0;

    SLAVE_CS_OUT &= ~SLAVE_CS_PIN;             // assert CS (active-low)
    SendUCB0Data(TransmitRegAddr);             // send command/tag
    __bis_SR_register(CPUOFF | GIE);           // wait for ISR to finish data phase
    SLAVE_CS_OUT |= SLAVE_CS_PIN;              // deassert CS
    return MasterMode;
}

// (Unused now; left as reference if you switch back to hex strings)
static void u16_to_hex4(uint16_t v, uint8_t *dst4){
    uint8_t i, nib;
    for(i=0;i<4;i++){
        nib = (v >> (12 - 4*i)) & 0xF;
        dst4[i] = (nib < 10) ? ('0' + nib) : ('A' + (nib - 10));
    }
}

// ---------- Init ----------
static void initClock16MHz(void){
    FRCTL0 = FRCTLPW | NWAITS_1;
    __bis_SR_register(SCG0);
    CSCTL3 |= SELREF__REFOCLK;
    CSCTL0 = 0;
    CSCTL1 = (CSCTL1 & ~DCORSEL_7) | DCORSEL_5;  // DCO = 16 MHz
    CSCTL2 = FLLD_0 + 487;
    __delay_cycles(3);
    __bic_SR_register(SCG0);
    while (CSCTL7 & (FLLUNLOCK0 | FLLUNLOCK1));
}

static void initSPI(void){
    UCB0CTLW0 = UCSWRST;
    // Mode 2: CPOL=1, CPHA=0; 8-bit, MSB-first, Master, synchronous, SMCLK
    UCB0CTLW0 |= UCCKPL | UCMSB | UCSYNC | UCMST | UCSSEL__SMCLK;
    UCB0BRW = 0x20;                              // divide SMCLK for lower SPI bitrate
    UCB0CTLW0 &= ~UCSWRST;
    UCB0IE |= UCRXIE;                             // RX ISR advances state machine
}

static void initADC(void){
    // Route P1.7 to ADC (A7)
    P1SEL1 |= BIT7;
    P1SEL0 |= BIT7;

    // Repeat single-channel on A7; interrupt on MEM0
    ADCCTL0 = 0;
    ADCCTL0 |= ADCSHT_2 | ADCMSC | ADCON;        // S&H 16 cycles, multiple sample, ON
    ADCCTL1 = 0;
    ADCCTL1 |= ADCSHS_0 | ADCSHP | ADCDIV_0 | ADCSSEL_0 | ADCCONSEQ_2;
    ADCCTL2 = 0;
    ADCCTL2 |= ADCPDIV0 | ADCRES_2;              // 12-bit result
    ADCMCTL0 = 0;
    ADCMCTL0 |= ADCSREF_0 | ADCINCH_7;           // AVCC/AVSS, channel A7 (P1.7)
    ADCIE    = ADCIE0;                            // enable MEM0 interrupt
    ADCCTL0 |= ADCENC | ADCSC;                    // enable + start free-running
}

static void initGPIO(void){
    PM5CTL0 &= ~LOCKLPM5;                         // unlock I/O (FRAM devices)

    // LEDs
    LED_RED_DIR |= LED_RED_PIN;  LED_RED_OUT &= ~LED_RED_PIN;
    LED_GRN_DIR |= LED_GRN_PIN;  LED_GRN_OUT &= ~LED_GRN_PIN;

    // SPI pins (UCB0: CLK/MOSI/MISO on P1.1/P1.2/P1.3)
    P1SEL0 |= BIT1 | BIT2 | BIT3;

    // CS and (optional) slave reset as GPIO
    SLAVE_CS_DIR |= SLAVE_CS_PIN;  SLAVE_CS_OUT |= SLAVE_CS_PIN; // CS idle high
    SLAVE_RST_DIR |= SLAVE_RST_PIN; SLAVE_RST_OUT |= SLAVE_RST_PIN;

    // S1 = P4.1: input, pull-up, falling-edge IRQ
    S1_DIR &= ~S1_PIN; S1_OUT |= S1_PIN; S1_REN |= S1_PIN;
    S1_IES |= S1_PIN;  S1_IFG &= ~S1_PIN; S1_IE |= S1_PIN;

    // S2 = P2.3: input, pull-up, falling-edge IRQ
    S2_DIR &= ~S2_PIN; S2_OUT |= S2_PIN; S2_REN |= S2_PIN;
    S2_IES |= S2_PIN;  S2_IFG &= ~S2_PIN; S2_IE |= S2_PIN;
}

// ---------- Main ----------
int main(void){
    WDTCTL = WDTPW | WDTHOLD;

    initClock16MHz();
    initGPIO();
    initSPI();
    initADC();   // start free-running conversions on A7 (P1.7)

    // Optional: reset pulse to any external SPI slave
    SLAVE_RST_OUT &= ~SLAVE_RST_PIN; __delay_cycles(100000);
    SLAVE_RST_OUT |=  SLAVE_RST_PIN; __delay_cycles(100000);

    for(;;){
        __bis_SR_register(LPM0_bits | GIE);       // sleep until any button

        if (pending_action == ACT_S1_HELLO){
            (void)SPI_Master_WriteReg(0xA5, (uint8_t*)HelloMsg, HELLO_LEN);
            __delay_cycles(160000);               // ~10 ms debounce
            while (!(S1_IN & S1_PIN)) { }         // wait until released (active-low)
            S1_IFG &= ~S1_PIN; S1_IE |= S1_PIN;   // re-enable S1
        } else if (pending_action == ACT_S2_SENDADC){
            uint8_t msg_len = build_adc_msg_dec(adc_latest, ADCMsg);
            (void)SPI_Master_WriteReg(0xB6, (uint8_t*)ADCMsg, msg_len);
            __delay_cycles(160000);
            while (!(S2_IN & S2_PIN)) { }
            S2_IFG &= ~S2_PIN; S2_IE |= S2_PIN;   // re-enable S2
        }
        pending_action = ACT_NONE;
    }
}

// ---------- ISRs ----------
// UCB0 SPI ISR drives the TX state machine
#if defined(__TI_COMPILER_VERSION__) || defined(__IAR_SYSTEMS_ICC__)
#pragma vector=USCI_B0_VECTOR
__interrupt
#endif
void USCI_B0_ISR(void){
    uint8_t rx;
    switch(__even_in_range(UCB0IV, USCI_SPI_UCTXIFG)){
        case USCI_SPI_UCRXIFG:
            rx = UCB0RXBUF; UCB0IFG &= ~UCRXIFG;
            switch (MasterMode){
                case TX_REG_ADDRESS_MODE:
                    if (RXByteCtr){ MasterMode = RX_DATA_MODE; SendUCB0Data(DUMMY); }
                    else { MasterMode = TX_DATA_MODE; SendUCB0Data(TransmitBuffer[TransmitIndex++]); TXByteCtr--; }
                    break;
                case TX_DATA_MODE:
                    if (TXByteCtr){ SendUCB0Data(TransmitBuffer[TransmitIndex++]); TXByteCtr--; }
                    else { MasterMode = IDLE_MODE; __bic_SR_register_on_exit(CPUOFF); }
                    break;
                case RX_DATA_MODE:
                    if (RXByteCtr){ ReceiveBuffer[ReceiveIndex++] = rx; RXByteCtr--; }
                    if (RXByteCtr == 0){ MasterMode = IDLE_MODE; __bic_SR_register_on_exit(CPUOFF); }
                    else { SendUCB0Data(DUMMY); }
                    break;
                default: break;
            }
            break;
        default: break;
    }
}

// S1: P4.1 — toggle RED LED and wake CPU to send "Hello World\n"
#if defined(__TI_COMPILER_VERSION__) || defined(__IAR_SYSTEMS_ICC__)
#pragma vector=PORT4_VECTOR
__interrupt
#endif
void PORT4_ISR(void){
    if (S1_IFG & S1_PIN){
        LED_RED_OUT ^= LED_RED_PIN;      // button feedback
        S1_IE  &= ~S1_PIN;               // debounce: disable until handled
        S1_IFG &= ~S1_PIN;
        pending_action = ACT_S1_HELLO;
        __bic_SR_register_on_exit(LPM0_bits);
    }
}

// S2: P2.3 — toggle GREEN LED and wake CPU to send "ADC=dddd\n"
#if defined(__TI_COMPILER_VERSION__) || defined(__IAR_SYSTEMS_ICC__)
#pragma vector=PORT2_VECTOR
__interrupt
#endif
void PORT2_ISR(void){
    if (S2_IFG & S2_PIN){
        LED_GRN_OUT ^= LED_GRN_PIN;      // button feedback
        S2_IE  &= ~S2_PIN;               // debounce: disable until handled
        S2_IFG &= ~S2_PIN;
        pending_action = ACT_S2_SENDADC;
        __bic_SR_register_on_exit(LPM0_bits);
    }
}

// ADC ISR – copies the latest A7 sample into adc_latest
#if defined(__TI_COMPILER_VERSION__) || defined(__IAR_SYSTEMS_ICC__)
#pragma vector=ADC_VECTOR
__interrupt
#endif
void ADC_ISR(void){
    uint16_t iv = ADCIV;                 // read/clear highest pending ADC IFG
    if (iv == ADCIV_ADCIFG) {            // MEM0 conversion complete
        adc_latest = ADCMEM0;            // newest sample from A7
    }
}
