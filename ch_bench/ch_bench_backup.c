#include "ch32fun.h"

// use defines to make more meaningful names for our GPIO pins
#define AP_EN PC3
#define RT_EN PC2
#define L_COM PC1
#define SW_SEL PA2

uint32_t last_press_time = 0;
int press_count =0;
int prev_state = FUN_HIGH;
int rt_state = 0;

int main()
{
	SystemInit();

	funGpioInitAll(); // Enable GPIOs
	
	funPinMode( AP_EN,     GPIO_Speed_10MHz | GPIO_CNF_OUT_PP ); // Set AP_EN to output
	funPinMode( RT_EN,     GPIO_Speed_10MHz | GPIO_CNF_OUT_PP ); // Set RT_EN to output
	funPinMode( L_COM,   GPIO_Speed_10MHz | GPIO_CNF_OUT_PP ); // Set L_COM to output
	funPinMode( SW_SEL,    GPIO_Speed_10MHz | GPIO_CNF_IN_FLOATING ); // Set SW_SEL to input with pull-up/pull-down
	while(1)
	{
	int sw_read = funDigitalRead( SW_SEL );
	if(sw_read == FUN_LOW && prev_state == FUN_HIGH )
	{
		last_press_time = SysTick->CNT;
		press_count = press_count + 1;
	}
	if(SysTick->CNT - last_press_time > 400000 )
	{
		press_count = 0;
	}
	if(press_count == 2 && rt_state == 0)
	{
		funDigitalWrite(RT_EN, FUN_HIGH);
		rt_state = 1;
		press_count = 0;
	}
	else if(press_count ==2 && rt_state == 1)
	{
		funDigitalWrite(RT_EN, FUN_LOW);
		rt_state = 0;
		press_count = 0;
	}
	prev_state = sw_read;

	Delay_Ms(20);




	}
}

		/*
		if( sw_read == FUN_LOW ){
			funDigitalWrite( AP_EN,     FUN_HIGH ); // Turn on AP_EN
			funDigitalWrite( RT_EN,     FUN_HIGH ); // Turn on RT_EN
			funDigitalWrite( L_COM,   FUN_HIGH ); // Turn on L_COM
		}
		else
		{
			funDigitalWrite( AP_EN,     FUN_LOW );  // Turn off AP_EN
			funDigitalWrite( RT_EN,     FUN_LOW );  // Turn off RT_EN
			funDigitalWrite( L_COM,   FUN_LOW );  // Turn off L_COM
		}
		Delay_Ms( 1 );
		*/
