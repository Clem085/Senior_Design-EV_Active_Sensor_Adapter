//------------------------------------------------------------------------------
//  Description: This file contains the Main Routine - "While" Operating System
//------------------------------------------------------------------------------

//------------------------------------------------------------------------------
// #include as of 10-6-25
// Header Files
#include  "msp430.h"
#include  "functions.h"
#include  "macros.h"
#include  "LCD.h"
#include  "ports.h"
#include  "Display.h"
#include  "timers.h"
#include  "ADC.h"
// Libraries
#include  <string.h>
#include  <stdio.h>

// Function Prototypes
void main(void);
void Display_Process(void);
void ADC_Reading(void);

// Global Variables
extern char display_line[4][11];
extern char *display[4];
extern volatile unsigned char display_changed;
extern volatile unsigned char update_display;
extern char backlight_status;

// ADC
extern volatile unsigned int ADC_Channel;
extern volatile unsigned int ADC_Left_Detect;
extern volatile unsigned int ADC_Right_Detect;
extern volatile unsigned int ADC_Thumb;
extern char adc_char[10];


void main(void)
{
    //    WDTCTL = WDTPW | WDTHOLD;   // stop watchdog timer

    //------------------------------------------------------------------------------
    // Main Program
    // This is the main routine for the program. Execution of code starts here.
    // The operating system is Back Ground Fore Ground.
    //
    //------------------------------------------------------------------------------
    PM5CTL0 &= ~LOCKLPM5;
    // Disable the GPIO power-on default high-impedance mode to activate
    // previously configured port settings
    Init_Ports();                        // Initialize Ports
    Init_Clocks();                       // Initialize Clock System
    Init_Timers();                       // Initialize Timers
    Init_LCD();                          // Initialize LCD
    Init_ADC();                          // Initialize ADC

    enable_interrupts();

    P1OUT &=  ~RED_LED;
    P6OUT &=  ~GRN_LED;
    backlight_status = ON;

    //------------------------------------------------------------------------------
    // Beginning of the "While" Operating System
    //------------------------------------------------------------------------------
    while (ALWAYS){
        Display_Process();
        backlight_control();

        ADC_Reading(); // Reads from Port P1.2
    }
    //------------------------------------------------------------------------------
}
