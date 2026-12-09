/*CH32V003 Lomenett firmware
SW_SEL is button
AP_EN is enable pin for AP3015A (OLED 3V8 Boost)
RT_EN is enable pin for RT9013 (3V3 LDO that powers everything else)
L_COM is communication between CH32 an RP2354. It expects a firmware pullup from RP2354 (IO18)
RP2354 Never sees the button being pulled to GND, it relies on CH32 pulling IO18 HIGH
CH32 applys direct button passthrough to RP2354
5 button presses enables RT_EN and AP_EN
5 button presses from ON state sends shutdown command to RP2354 over L_COM
5ms HIGH 5ms LOW cyled 4 times
After the CH32 sends this signal it turns that pin into an input
After the RP2354 recieves this signal it turns IO18 into an output
RP2354 sends shutdown sequence to OLED, Once OLED is off it tells CH32 it is OK to power down
CH32 listens for L_COM to be pulled low. When pulled low it cuts power to AP and then to RT, then flips it back into output and enters sleep state
ch32 wakes when SW_SEL is pulled low, goes back to sleep after n presses if no power on command recieved
PWR_LOCK is communication line. RP2354 can pull it high if in the middle of write command or any action that should prevent shutdown
If PWR_LOCK is pulled high the CH32 refuses powerdown
*/

#include "ch32fun.h"
#include "ch32v003hw.h"

// use defines to make more meaningful names for our GPIO pins
#define AP_EN PC3
#define RT_EN PC2
#define L_COM PC1
#define SW_SEL PA2
#define PWR_LOCK PA1

uint32_t last_press_time = 0;
uint32_t wait_start =0;
int press_count =0;
int prev_state = FUN_HIGH;
int rt_state = 0;

void shtdwnSignal(void){ //sends shutdown signal to rp2354 and turns L_COM into input
	for(int i = 0; i < 4; i++){
		funDigitalWrite(L_COM, FUN_HIGH);
		Delay_Ms(5);
		funDigitalWrite(L_COM, FUN_LOW);
		Delay_Ms(5);
	}
	funPinMode( L_COM, GPIO_CNF_IN_FLOATING );
}

int main()
{
	SystemInit();

	funGpioInitAll(); // Enable GPIOs

	funPinMode( AP_EN,     GPIO_Speed_10MHz | GPIO_CNF_OUT_PP ); // Set AP_EN to output
	funPinMode( RT_EN,     GPIO_Speed_10MHz | GPIO_CNF_OUT_PP ); // Set RT_EN to output
	funPinMode( L_COM,   GPIO_Speed_10MHz | GPIO_CNF_OUT_PP ); // Set L_COM to output
	funPinMode( SW_SEL, GPIO_CNF_IN_FLOATING ); //set to floating input
//	funPinMode(PWR_LOCK, GPIO_CNF_IN_FLOATING);  //set PWR_LOCK to floating input uncomment on final
	funPinMode(PWR_LOCK, GPIO_CNF_IN_PUPD); // need pull downs for test code. comment this out on final
	funDigitalWrite(PWR_LOCK, FUN_LOW); // comment this out on final
	while(1)
	{
		int sw_read = funDigitalRead( SW_SEL );
		if(sw_read == FUN_LOW) // pulls SW_SEL high when button pressed
		{
			funDigitalWrite(L_COM, FUN_HIGH);
		}
		if(sw_read == FUN_HIGH) // pulls SW_SEL low when button not pressed
		{
			funDigitalWrite(L_COM, FUN_LOW);
		}
		if(sw_read == FUN_LOW && prev_state == FUN_HIGH ) // if button is pressed AND prev state was not pressed count the press
		{
			last_press_time = SysTick->CNT;
			press_count = press_count + 1;
		}
		if(SysTick->CNT - last_press_time > 1900000 ) // if no press is recieved in time reset press counter
		{
			press_count = 0;
		}
		if(press_count == 5 && rt_state == 0) // when press counter reaches 5 and device is in off state, turn it on
		{
			funDigitalWrite(RT_EN, FUN_HIGH);
			Delay_Ms(40);
			funDigitalWrite(AP_EN, FUN_HIGH);
			rt_state = 1;
			press_count = 0;
		}
		else if(press_count == 5 && rt_state == 1 && funDigitalRead(PWR_LOCK) == FUN_LOW) // if press counter reaches 5 and device is in on state and not locked out attempts power down sequence
		{
			int wait_start = SysTick->CNT;
			shtdwnSignal();
			Delay_Ms(5);
			while (funDigitalRead (L_COM) == FUN_HIGH){ //rp2354 changes IO18 from input to output after shutdown command is recieved waits for rp2354 to pull pin low as OK
				if( SysTick->CNT - wait_start > 24000000) //time out if no OK recieved, power down anyways
				{
					break;
				}
			}
			funDigitalWrite(AP_EN, FUN_LOW);
			Delay_Ms(40);
			funDigitalWrite(RT_EN, FUN_LOW);
			rt_state = 0;
			funPinMode( L_COM,   GPIO_Speed_10MHz | GPIO_CNF_OUT_PP );
			press_count = 0;

		}
		prev_state = sw_read; //update previous state at end of loop
		Delay_Ms(20);
	}
}
