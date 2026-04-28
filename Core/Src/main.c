#include "stm32f3xx.h"
#include <stdint.h>

/*
 * STM32F303RE bare-metal ADXL345 -> CAN test
 *
 * ADXL345 wiring (SPI mode):
 *   PA4  -> CS
 *   PA5  -> SCL  (SPI1_SCK, AF5)
 *   PA6  <- SDO  (SPI1_MISO, AF5)
 *   PA7  -> SDA  (SPI1_MOSI, AF5)
 *   3.3V -> VCC
 *   GND  -> GND
 *
 * CAN:
 *   PA11 <- CAN_RX (AF9)
 *   PA12 -> CAN_TX (AF9)
 *
 * PWM/PPM input test:
 *   PA0 <- PWM/PPM signal (TIM2_CH1, AF1)
 *
 * UART2 (optional startup debug only):
 *   PA2 -> TX (AF7)
 *   PA3 -> RX (AF7)
 *   115200 baud
 *
 * LED:
 *   PC8 as GPIO output
 *
 * Behavior:
 *   - Boots, checks ADXL345 DEVID
 *   - Initializes ADXL345
 *   - Samples X/Y/Z every 5 ms
 *   - Sends one CAN frame:
 *
 *       ID 0x100
 *       Byte0-1 : X int16 little-endian
 *       Byte2-3 : Y int16 little-endian
 *       Byte4-5 : Z int16 little-endian
 *       Byte6   : sample counter
 *       Byte7   : flags (bit0 = ADXL345 OK)
 */

static volatile uint32_t g_ms_ticks = 0;

static volatile uint8_t  g_devid = 0x00;
static volatile int16_t  g_x = 0;
static volatile int16_t  g_y = 0;
static volatile int16_t  g_z = 0;

static volatile uint32_t g_pwm_pulse_us = 0U;
static volatile uint8_t  g_pwm_pulse_valid = 0U;
static volatile uint32_t g_pwm_rise_us = 0U;
static volatile uint8_t  g_pwm_wait_falling = 0U;

/* ----------------------------- Time base ----------------------------- */

void SysTick_Handler(void)
{
    g_ms_ticks++;
}

static void systick_init(void)
{
    SysTick->LOAD = 8000U - 1U; /* 1 ms @ 8 MHz HSI */
    SysTick->VAL  = 0U;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk |
                    SysTick_CTRL_TICKINT_Msk   |
                    SysTick_CTRL_ENABLE_Msk;
}

static void delay_ms(uint32_t ms)
{
    uint32_t start = g_ms_ticks;
    while ((g_ms_ticks - start) < ms)
    {
        /* wait */
    }
}

/* ----------------------------- LED ----------------------------- */

static void led_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOCEN;

    GPIOC->MODER &= ~(3U << (8U * 2U));
    GPIOC->MODER |=  (1U << (8U * 2U));
    GPIOC->OTYPER &= ~(1U << 8U);
    GPIOC->PUPDR  &= ~(3U << (8U * 2U));
}

static void led_on(void)
{
    GPIOC->BSRR = (1U << 8U);
}

static void led_off(void)
{
    GPIOC->BSRR = (1U << (8U + 16U));
}

static void led_toggle(void)
{
    GPIOC->ODR ^= (1U << 8U);
}

/* ----------------------------- UART2 ----------------------------- */

static void uart2_gpio_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    /* PA2 TX, PA3 RX -> AF7 */
    GPIOA->MODER &= ~((3U << (2U * 2U)) | (3U << (3U * 2U)));
    GPIOA->MODER |=  ((2U << (2U * 2U)) | (2U << (3U * 2U)));

    GPIOA->AFR[0] &= ~((0xFU << (2U * 4U)) | (0xFU << (3U * 4U)));
    GPIOA->AFR[0] |=  ((7U   << (2U * 4U)) | (7U   << (3U * 4U)));

    GPIOA->OSPEEDR |= ((3U << (2U * 2U)) | (3U << (3U * 2U)));
}

static void uart2_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;

    /* 8 MHz / 115200 ≈ 69.44 -> BRR = 69 */
    USART2->BRR = 69U;
    USART2->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

static void uart2_write_char(char c)
{
    while ((USART2->ISR & USART_ISR_TXE) == 0U)
    {
        /* wait */
    }
    USART2->TDR = (uint8_t)c;
}

static void uart2_write_str(const char *s)
{
    while (*s != '\0')
    {
        uart2_write_char(*s++);
    }
}

static void uart2_write_hex8(uint8_t v)
{
    const char hex[] = "0123456789ABCDEF";
    uart2_write_char(hex[(v >> 4) & 0x0F]);
    uart2_write_char(hex[v & 0x0F]);
}


static void uart2_write_hex32(uint32_t v)
{
    const char hex[] = "0123456789ABCDEF";
    for (int shift = 28; shift >= 0; shift -= 4)
    {
        uart2_write_char(hex[(v >> (uint32_t)shift) & 0x0FU]);
    }
}

static void uart2_write_reg32(const char *name, uint32_t value)
{
    uart2_write_str(name);
    uart2_write_str("=0x");
    uart2_write_hex32(value);
    uart2_write_str("\r\n");
}

static void uart2_write_i32(int32_t value)
{
    char buffer[12];
    int index = 0;

    if (value == 0)
    {
        uart2_write_char('0');
        return;
    }

    if (value < 0)
    {
        uart2_write_char('-');
        value = -value;
    }

    while (value > 0 && index < (int)sizeof(buffer))
    {
        buffer[index++] = (char)('0' + (value % 10));
        value /= 10;
    }

    while (index > 0)
    {
        uart2_write_char(buffer[--index]);
    }
}


/* ----------------------------- PWM/PPM input on PA0 ----------------------------- */

static void pwm_input_pa0_tim2_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;

    /* PA0 -> TIM2_CH1, AF1 */
    GPIOA->MODER &= ~(3U << (0U * 2U));
    GPIOA->MODER |=  (2U << (0U * 2U));

    GPIOA->AFR[0] &= ~(0xFU << (0U * 4U));
    GPIOA->AFR[0] |=  (1U   << (0U * 4U));

    GPIOA->PUPDR &= ~(3U << (0U * 2U));
    GPIOA->OSPEEDR |= (3U << (0U * 2U));

    /* TIM2 runs at 1 MHz: 1 tick = 1 us, assuming 8 MHz timer clock. */
    TIM2->CR1 = 0U;
    TIM2->PSC = 8U - 1U;
    TIM2->ARR = 0xFFFFFFFFU;
    TIM2->CNT = 0U;

    /* Force immediate prescaler reload so TIM2 ticks at 1 MHz immediately. */
    TIM2->EGR = TIM_EGR_UG;
    TIM2->SR = 0U;

    /* Channel 1 input, mapped on TI1. */
    TIM2->CCMR1 &= ~(3U << 0U);
    TIM2->CCMR1 |=  (1U << 0U);

    /* Optional small digital filter on input capture. */
    TIM2->CCMR1 &= ~(0xFU << 4U);
    TIM2->CCMR1 |=  (3U   << 4U);

    /* Start by capturing the rising edge. */
    TIM2->CCER &= ~(TIM_CCER_CC1E | TIM_CCER_CC1P | TIM_CCER_CC1NP);
    TIM2->CCER |= TIM_CCER_CC1E;

    TIM2->SR = 0U;
    TIM2->DIER |= TIM_DIER_CC1IE;

    NVIC_EnableIRQ(TIM2_IRQn);

    TIM2->CR1 |= TIM_CR1_CEN;
}

void TIM2_IRQHandler(void)
{
    if ((TIM2->SR & TIM_SR_CC1IF) != 0U)
    {
        uint32_t capture = TIM2->CCR1;

        TIM2->SR &= ~TIM_SR_CC1IF;

        if (g_pwm_wait_falling == 0U)
        {
            g_pwm_rise_us = capture;
            g_pwm_wait_falling = 1U;

            /* Next capture on falling edge. */
            TIM2->CCER &= ~TIM_CCER_CC1E;
            TIM2->CCER |= TIM_CCER_CC1P;
            TIM2->CCER |= TIM_CCER_CC1E;
        }
        else
        {
            g_pwm_pulse_us = capture - g_pwm_rise_us;
            g_pwm_pulse_valid = 1U;
            g_pwm_wait_falling = 0U;

            /* Next capture on rising edge. */
            TIM2->CCER &= ~TIM_CCER_CC1E;
            TIM2->CCER &= ~TIM_CCER_CC1P;
            TIM2->CCER |= TIM_CCER_CC1E;
        }
    }

    if ((TIM2->SR & TIM_SR_CC1OF) != 0U)
    {
        TIM2->SR &= ~TIM_SR_CC1OF;
    }
}

/* ----------------------------- SPI1 GPIO ----------------------------- */

static void gpio_spi1_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    /* PA4 as GPIO output for CS */
    GPIOA->MODER &= ~(3U << (4U * 2U));
    GPIOA->MODER |=  (1U << (4U * 2U));
    GPIOA->OTYPER &= ~(1U << 4U);
    GPIOA->OSPEEDR |= (3U << (4U * 2U));
    GPIOA->BSRR = (1U << 4U); /* CS idle high */

    /* PA5/PA6/PA7 as AF5 for SPI1 */
    GPIOA->MODER &= ~((3U << (5U * 2U)) |
                      (3U << (6U * 2U)) |
                      (3U << (7U * 2U)));
    GPIOA->MODER |=  ((2U << (5U * 2U)) |
                      (2U << (6U * 2U)) |
                      (2U << (7U * 2U)));

    GPIOA->AFR[0] &= ~((0xFU << (5U * 4U)) |
                       (0xFU << (6U * 4U)) |
                       (0xFU << (7U * 4U)));
    GPIOA->AFR[0] |=  ((5U << (5U * 4U)) |
                       (5U << (6U * 4U)) |
                       (5U << (7U * 4U)));

    GPIOA->OSPEEDR |= ((3U << (5U * 2U)) |
                       (3U << (6U * 2U)) |
                       (3U << (7U * 2U)));

    GPIOA->PUPDR &= ~((3U << (5U * 2U)) |
                      (3U << (6U * 2U)) |
                      (3U << (7U * 2U)));
}

/* ----------------------------- SPI1 Core ----------------------------- */

static void spi1_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;

    SPI1->CR1 = 0U;
    SPI1->CR2 = 0U;

    SPI1->CR1 =
        SPI_CR1_MSTR |
        SPI_CR1_SSM  |
        SPI_CR1_SSI  |
        SPI_CR1_CPOL |
        SPI_CR1_CPHA |
        SPI_CR1_BR_1 |
        SPI_CR1_BR_0;   /* fPCLK / 64 */

    SPI1->CR2 =
        SPI_CR2_FRXTH |
        (7U << SPI_CR2_DS_Pos);   /* 8-bit */

    SPI1->CR1 |= SPI_CR1_SPE;
}

static inline void adxl_cs_low(void)
{
    GPIOA->BSRR = (1U << (4U + 16U));
}

static inline void adxl_cs_high(void)
{
    GPIOA->BSRR = (1U << 4U);
}

static int spi1_transfer_timeout(uint8_t tx, uint8_t *rx, uint32_t timeout_ms)
{
    uint32_t start = g_ms_ticks;

    while ((SPI1->SR & SPI_SR_TXE) == 0U)
    {
        if ((g_ms_ticks - start) >= timeout_ms)
        {
            return -1;
        }
    }

    *((volatile uint8_t *)&SPI1->DR) = tx;

    start = g_ms_ticks;
    while ((SPI1->SR & SPI_SR_RXNE) == 0U)
    {
        if ((g_ms_ticks - start) >= timeout_ms)
        {
            return -2;
        }
    }

    *rx = *((volatile uint8_t *)&SPI1->DR);
    return 0;
}

/* ----------------------------- ADXL345 ----------------------------- */

#define ADXL345_REG_DEVID        0x00U
#define ADXL345_REG_BW_RATE      0x2CU
#define ADXL345_REG_POWER_CTL    0x2DU
#define ADXL345_REG_DATA_FORMAT  0x31U
#define ADXL345_REG_DATAX0       0x32U

#define ADXL345_DEVID_VALUE      0xE5U

static int adxl345_write_reg(uint8_t reg, uint8_t value)
{
    uint8_t dummy = 0;
    int rc;

    adxl_cs_low();

    rc = spi1_transfer_timeout((uint8_t)(reg & 0x3FU), &dummy, 10U);
    if (rc != 0)
    {
        adxl_cs_high();
        return rc;
    }

    rc = spi1_transfer_timeout(value, &dummy, 10U);
    adxl_cs_high();

    return rc;
}

static int adxl345_read_reg(uint8_t reg, uint8_t *value)
{
    uint8_t dummy = 0;
    int rc;

    adxl_cs_low();

    rc = spi1_transfer_timeout((uint8_t)(reg | 0x80U), &dummy, 10U);
    if (rc != 0)
    {
        adxl_cs_high();
        return rc;
    }

    rc = spi1_transfer_timeout(0x00U, value, 10U);
    adxl_cs_high();

    return rc;
}

static int adxl345_read_multi(uint8_t start_reg, uint8_t *buf, uint8_t len)
{
    uint8_t i;
    uint8_t dummy = 0;
    int rc;

    adxl_cs_low();

    rc = spi1_transfer_timeout((uint8_t)(start_reg | 0xC0U), &dummy, 10U);
    if (rc != 0)
    {
        adxl_cs_high();
        return rc;
    }

    for (i = 0; i < len; i++)
    {
        rc = spi1_transfer_timeout(0x00U, &buf[i], 10U);
        if (rc != 0)
        {
            adxl_cs_high();
            return rc;
        }
    }

    adxl_cs_high();
    return 0;
}

static int adxl345_init(void)
{
    int rc;

    rc = adxl345_write_reg(ADXL345_REG_BW_RATE, 0x0DU);
    if (rc != 0) return rc;

    rc = adxl345_write_reg(ADXL345_REG_DATA_FORMAT, 0x0BU);
    if (rc != 0) return rc;

    rc = adxl345_write_reg(ADXL345_REG_POWER_CTL, 0x08U);
    if (rc != 0) return rc;

    return 0;
}

static int adxl345_read_xyz(int16_t *x, int16_t *y, int16_t *z)
{
    uint8_t buf[6];
    int rc = adxl345_read_multi(ADXL345_REG_DATAX0, buf, 6U);
    if (rc != 0)
    {
        return rc;
    }

    *x = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
    *y = (int16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
    *z = (int16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));
    return 0;
}

/* ----------------------------- CAN GPIO ----------------------------- */

static void gpio_can_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    /*
     * bxCAN pins on STM32F303RE:
     *   PA11 = CAN_RX, AF9
     *   PA12 = CAN_TX, AF9
     *
     * SN65HVD230 wiring:
     *   PA12 CAN_TX -> TXD / D / CTX
     *   PA11 CAN_RX <- RXD / R / CRX
     */

    /* PA11/PA12 alternate function mode. */
    GPIOA->MODER &= ~((3U << (11U * 2U)) |
                      (3U << (12U * 2U)));
    GPIOA->MODER |=  ((2U << (11U * 2U)) |
                      (2U << (12U * 2U)));

    /* Push-pull. */
    GPIOA->OTYPER &= ~((1U << 11U) |
                       (1U << 12U));

    /* No pull-up / no pull-down. */
    GPIOA->PUPDR &= ~((3U << (11U * 2U)) |
                      (3U << (12U * 2U)));

    /* High speed. */
    GPIOA->OSPEEDR &= ~((3U << (11U * 2U)) |
                        (3U << (12U * 2U)));
    GPIOA->OSPEEDR |=  ((3U << (11U * 2U)) |
                        (3U << (12U * 2U)));

    /* AF9 on PA11 and PA12. AFR[1] controls PA8..PA15. */
    GPIOA->AFR[1] &= ~((0xFU << ((11U - 8U) * 4U)) |
                       (0xFU << ((12U - 8U) * 4U)));
    GPIOA->AFR[1] |=  ((9U   << ((11U - 8U) * 4U)) |
                       (9U   << ((12U - 8U) * 4U)));
}

static void gpio_can_debug_dump(const char *tag)
{
    uart2_write_str(tag);
    uart2_write_str("\r\n");
    uart2_write_reg32("  GPIOA_MODER ", GPIOA->MODER);
    uart2_write_reg32("  GPIOA_OTYPER", GPIOA->OTYPER);
    uart2_write_reg32("  GPIOA_OSPEEDR", GPIOA->OSPEEDR);
    uart2_write_reg32("  GPIOA_PUPDR ", GPIOA->PUPDR);
    uart2_write_reg32("  GPIOA_AFRH  ", GPIOA->AFR[1]);
    uart2_write_reg32("  GPIOA_IDR   ", GPIOA->IDR);
    uart2_write_reg32("  GPIOA_ODR   ", GPIOA->ODR);
}

/* ----------------------------- CAN Core ----------------------------- */

static void can_filter_accept_all_init(void)
{
    CAN->FMR |= CAN_FMR_FINIT;

    CAN->FS1R |= CAN_FS1R_FSC0;
    CAN->FM1R &= ~CAN_FM1R_FBM0;
    CAN->FFA1R &= ~CAN_FFA1R_FFA0;

    CAN->sFilterRegister[0].FR1 = 0x00000000U;
    CAN->sFilterRegister[0].FR2 = 0x00000000U;

    CAN->FA1R |= CAN_FA1R_FACT0;
    CAN->FMR &= ~CAN_FMR_FINIT;
}

static void can_init_500k_hsi8(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_CANEN;

    /* Reset bxCAN to start from a known state. */
    RCC->APB1RSTR |= RCC_APB1RSTR_CANRST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_CANRST;

    /* Enter initialization mode. */
    CAN->MCR = CAN_MCR_INRQ;
    while ((CAN->MSR & CAN_MSR_INAK) == 0U)
    {
        /* wait */
    }

    /*
     * Normal mode:
     * - ABOM = automatic bus-off management
     * - NART = 0 => automatic retransmission enabled
     */
    CAN->MCR |= CAN_MCR_ABOM;
    CAN->MCR &= ~CAN_MCR_NART;

    /*
     * HSI/PCLK1 = 8 MHz.
     * Bit time = 1 sync + 13 BS1 + 2 BS2 = 16 TQ.
     * Prescaler = 1.
     * Bitrate = 8 MHz / 16 = 500 kbit/s.
     * Sample point = 87.5 %.
     *
     * BTR encoding:
     *   SJW value = SJW_TQ - 1
     *   TS1 value = BS1_TQ - 1
     *   TS2 value = BS2_TQ - 1
     *   BRP value = Prescaler - 1
     */
    CAN->BTR = (0U  << 31) |  /* LBKM = 0: loopback off */
               (0U  << 30) |  /* SILM = 0: silent off   */
               (0U  << 24) |  /* SJW = 1 TQ             */
               (1U  << 20) |  /* BS2 = 2 TQ             */
               (12U << 16) |  /* BS1 = 13 TQ            */
               (0U  << 0);    /* Prescaler = 1          */

    can_filter_accept_all_init();

    /* Leave initialization mode. */
    CAN->MCR &= ~CAN_MCR_INRQ;
    while (CAN->MSR & CAN_MSR_INAK)
    {
        /* wait */
    }
}

static void can_debug_dump(const char *tag)
{
    uart2_write_str(tag);
    uart2_write_str("\r\n");
    uart2_write_reg32("  CAN_MCR", CAN->MCR);
    uart2_write_reg32("  CAN_MSR", CAN->MSR);
    uart2_write_reg32("  CAN_TSR", CAN->TSR);
    uart2_write_reg32("  CAN_ESR", CAN->ESR);
    uart2_write_reg32("  CAN_BTR", CAN->BTR);
}

static void can_abort_mailbox0(void)
{
    CAN->TSR |= CAN_TSR_ABRQ0;
}

static int can_send_std(uint16_t std_id, const uint8_t *data, uint8_t len)
{
    uint32_t tir;
    uint32_t tdtr = 0U;
    uint32_t tdlr = 0U;
    uint32_t tdhr = 0U;
    uint32_t mailbox = 0U;

    if (len > 8U)
    {
        return -1;
    }

    /*
     * Use any free transmit mailbox.
     * This is important now because we send two frames per sample:
     *   arbitration ID 0x100 -> vibration
     *   arbitration ID 0x101 -> PWM throttle
     */
    if ((CAN->TSR & CAN_TSR_TME0) != 0U)
    {
        mailbox = 0U;
    }
    else if ((CAN->TSR & CAN_TSR_TME1) != 0U)
    {
        mailbox = 1U;
    }
    else if ((CAN->TSR & CAN_TSR_TME2) != 0U)
    {
        mailbox = 2U;
    }
    else
    {
        return -2;
    }

    tir = ((uint32_t)(std_id & 0x7FFU) << 21);
    tdtr = (uint32_t)(len & 0x0FU);

    if (len > 0U) tdlr |= ((uint32_t)data[0] << 0);
    if (len > 1U) tdlr |= ((uint32_t)data[1] << 8);
    if (len > 2U) tdlr |= ((uint32_t)data[2] << 16);
    if (len > 3U) tdlr |= ((uint32_t)data[3] << 24);

    if (len > 4U) tdhr |= ((uint32_t)data[4] << 0);
    if (len > 5U) tdhr |= ((uint32_t)data[5] << 8);
    if (len > 6U) tdhr |= ((uint32_t)data[6] << 16);
    if (len > 7U) tdhr |= ((uint32_t)data[7] << 24);

    CAN->sTxMailBox[mailbox].TDTR = tdtr;
    CAN->sTxMailBox[mailbox].TDLR = tdlr;
    CAN->sTxMailBox[mailbox].TDHR = tdhr;
    CAN->sTxMailBox[mailbox].TIR  = tir | CAN_TI0R_TXRQ;

    return 0;
}

static void can_send_pwm_frame(uint16_t pwm_us, uint8_t counter, uint8_t flags)
{
    uint8_t payload[8];

    payload[0] = (uint8_t)(pwm_us & 0xFFU);
    payload[1] = (uint8_t)((pwm_us >> 8) & 0xFFU);
    payload[2] = 0U;
    payload[3] = 0U;
    payload[4] = 0U;
    payload[5] = 0U;
    payload[6] = counter;
    payload[7] = flags;

    (void)can_send_std(0x101U, payload, 8U);
}


/* ----------------------------- Main ----------------------------- */

int main(void)
{
    uint8_t sample_counter = 0U;
    uint8_t pwm_counter = 0U;
    uint8_t flags = 0U;
    uint8_t can_payload[8];
    int rc;
    uint32_t last_pwm_print_ms = 0U;

    systick_init();
    led_init();
    uart2_gpio_init();
    uart2_init();
    pwm_input_pa0_tim2_init();
    gpio_spi1_init();
    spi1_init();
    uart2_write_str("\r\n--- STM32 ADXL345 + CAN DEBUG BOOT ---\r\n");
    uart2_write_str("UART2 OK: 115200 baud on PA2(TX) / PA3(RX)\r\n");
    uart2_write_str("PWM input OK: PA0 = TIM2_CH1 input capture, 1 tick = 1 us\r\n");

    uart2_write_str("Init GPIO CAN PA11=RX PA12=TX AF9...\r\n");
    gpio_can_init();
    gpio_can_debug_dump("GPIOA status after CAN GPIO init");

    uart2_write_str("Init CAN 500 kbit/s: HSI/PCLK1=8 MHz, Prescaler=1, BS1=13TQ, BS2=2TQ\r\n");
    can_init_500k_hsi8();
    gpio_can_debug_dump("GPIOA status after CAN peripheral init");
    can_debug_dump("CAN status after init");

    delay_ms(10);

    uart2_write_str("ADXL345 + CAN test\r\n");

    rc = adxl345_read_reg(ADXL345_REG_DEVID, (uint8_t *)&g_devid);
    if (rc != 0)
    {
        uart2_write_str("ERROR: ADXL345 DEVID read failed\r\n");
        while (1)
        {
            led_toggle();
            delay_ms(100);
        }
    }

    uart2_write_str("DEVID=0x");
    uart2_write_hex8(g_devid);
    uart2_write_str("\r\n");

    if (g_devid != ADXL345_DEVID_VALUE)
    {
        uart2_write_str("ERROR: unexpected DEVID\r\n");
        while (1)
        {
            led_toggle();
            delay_ms(100);
        }
    }

    rc = adxl345_init();
    if (rc != 0)
    {
        uart2_write_str("ERROR: ADXL345 init failed\r\n");
        while (1)
        {
            led_toggle();
            delay_ms(100);
        }
    }

    flags |= 0x01U;

    led_on();
    delay_ms(300);
    led_off();

    uart2_write_str("ADXL345 init OK\r\n");
    uart2_write_str("Sending CAN frames: arbitration ID 0x100=vibration, 0x101=PWM throttle\r\n");

    while (1)
    {
        rc = adxl345_read_xyz((int16_t *)&g_x, (int16_t *)&g_y, (int16_t *)&g_z);
        if (rc != 0)
        {
            uart2_write_str("ERROR: XYZ read failed\r\n");
            while (1)
            {
                led_toggle();
                delay_ms(100);
            }
        }

        can_payload[0] = (uint8_t)(g_x & 0xFF);
        can_payload[1] = (uint8_t)((g_x >> 8) & 0xFF);
        can_payload[2] = (uint8_t)(g_y & 0xFF);
        can_payload[3] = (uint8_t)((g_y >> 8) & 0xFF);
        can_payload[4] = (uint8_t)(g_z & 0xFF);
        can_payload[5] = (uint8_t)((g_z >> 8) & 0xFF);
        can_payload[6] = sample_counter++;
        can_payload[7] = flags;

        (void)can_send_std(0x100U, can_payload, 8U);

        if (g_pwm_pulse_valid != 0U)
        {
            can_send_pwm_frame((uint16_t)g_pwm_pulse_us, pwm_counter++, 0U);
        }

        if ((g_ms_ticks - last_pwm_print_ms) >= 100U)
        {
            last_pwm_print_ms = g_ms_ticks;

            uart2_write_str("PWM_PA0_us=");
            if (g_pwm_pulse_valid != 0U)
            {
                uart2_write_i32((int32_t)g_pwm_pulse_us);
            }
            else
            {
                uart2_write_str("NO_SIGNAL");
            }
            uart2_write_str("\r\n");
        }

        led_toggle();
        delay_ms(2);
    }
}

