#include "stm32f3xx.h"
#include <stdint.h>

/* ===================== Global time ===================== */

static volatile uint32_t g_ms_ticks = 0;

void SysTick_Handler(void)
{
    g_ms_ticks++;
}

static void systick_init(void)
{
    SysTick->LOAD = 8000 - 1; // 1ms @ 8 MHz
    SysTick->VAL  = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk |
                    SysTick_CTRL_TICKINT_Msk   |
                    SysTick_CTRL_ENABLE_Msk;
}

static void delay_ms(uint32_t ms)
{
    uint32_t start = g_ms_ticks;
    while ((g_ms_ticks - start) < ms);
}

/* ===================== LED ===================== */

static void led_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    GPIOA->MODER &= ~(3U << (5 * 2));
    GPIOA->MODER |=  (1U << (5 * 2));

    GPIOA->OTYPER &= ~(1U << 5);
    GPIOA->PUPDR  &= ~(3U << (5 * 2));
}

static void led_toggle(void)
{
    GPIOA->ODR ^= (1U << 5);
}

/* ===================== GPIO CAN ===================== */

static void gpio_can_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    /* PA11 RX / PA12 TX */

    GPIOA->MODER &= ~((3U << (11*2)) | (3U << (12*2)));
    GPIOA->MODER |=  ((2U << (11*2)) | (2U << (12*2)));

    GPIOA->AFR[1] &= ~((0xF << ((11-8)*4)) | (0xF << ((12-8)*4)));
    GPIOA->AFR[1] |=  ((9U << ((11-8)*4)) | (9U << ((12-8)*4)));

    GPIOA->OSPEEDR |= ((3U << (11*2)) | (3U << (12*2)));
}

/* ===================== CAN ===================== */

static void can_filter_init(void)
{
    CAN->FMR |= CAN_FMR_FINIT;

    CAN->FS1R |= CAN_FS1R_FSC0;
    CAN->FM1R &= ~CAN_FM1R_FBM0;
    CAN->FFA1R &= ~CAN_FFA1R_FFA0;

    CAN->sFilterRegister[0].FR1 = 0;
    CAN->sFilterRegister[0].FR2 = 0;

    CAN->FA1R |= CAN_FA1R_FACT0;

    CAN->FMR &= ~CAN_FMR_FINIT;
}

static void can_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_CANEN;

    CAN->MCR |= CAN_MCR_INRQ;
    while (!(CAN->MSR & CAN_MSR_INAK));

    /*
     * 500 kbit/s @ 8 MHz
     * 16 tq → BRP=1, TS1=13, TS2=2
     */
    CAN->BTR = (1 << 20) | (12 << 16) | (0 << 0);

    can_filter_init();

    CAN->MCR &= ~CAN_MCR_INRQ;
    while (CAN->MSR & CAN_MSR_INAK);
}

static void can_send(uint16_t id, uint8_t *data, uint8_t len)
{
    if (!(CAN->TSR & CAN_TSR_TME0))
        return;

    CAN->sTxMailBox[0].TDTR = len;

    CAN->sTxMailBox[0].TDLR =
        (data[0]) |
        (data[1] << 8) |
        (data[2] << 16) |
        (data[3] << 24);

    CAN->sTxMailBox[0].TDHR =
        (data[4]) |
        (data[5] << 8) |
        (data[6] << 16) |
        (data[7] << 24);

    CAN->sTxMailBox[0].TIR = (id << 21) | CAN_TI0R_TXRQ;
}

/* ===================== MAIN ===================== */

int main(void)
{
    uint8_t data[8] = {0x11, 0x22, 0x33, 0x44, 0, 0, 0, 0};

    systick_init();
    led_init();
    gpio_can_init();
    can_init();

    while (1)
    {
        can_send(0x123, data, 4);

        led_toggle();

        delay_ms(500);
    }
}