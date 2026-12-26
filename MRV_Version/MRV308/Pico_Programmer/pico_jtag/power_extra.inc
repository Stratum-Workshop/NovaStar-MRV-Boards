// MRV308 supply relay: Pico GP14, HIGH = supply ON (confirmed 2026-12-14).
// power_bus_release() must release every signal connected to the unpowered board.
#define MRV_POWER_GPIO 14u
static void power_init(void){
 gpio_init(MRV_POWER_GPIO);
 gpio_put(MRV_POWER_GPIO,1); // preload before enabling the output
 gpio_set_drive_strength(MRV_POWER_GPIO,GPIO_DRIVE_STRENGTH_2MA);
 gpio_set_slew_rate(MRV_POWER_GPIO,GPIO_SLEW_RATE_SLOW);
 gpio_disable_pulls(MRV_POWER_GPIO);
 gpio_set_dir(MRV_POWER_GPIO,GPIO_OUT);
}
static void power_command(const char *command){
 char token[4]={0},extra;
 if(sscanf(command," %3s %c",token,&extra)!=1 ||
    (strcmp(token,"?") && strcmp(token,"0") && strcmp(token,"1"))){
  puts("{\"error\":\"power_arguments\"}");return;
 }
 if(!strcmp(token,"0")){power_bus_release();gpio_put(MRV_POWER_GPIO,0);}
 if(!strcmp(token,"1"))gpio_put(MRV_POWER_GPIO,1);
 printf("{\"kind\":\"board_power\",\"gpio\":14,\"active_high\":true,\"on\":%s}\n",
        gpio_get(MRV_POWER_GPIO)?"true":"false");
}
