#include "../../include/driverHeaders/uart.h"
#include<stdint.h>
#include "../../include/lib/dbt.h"
#include "../../include/lib/fetch_meta_ext_arrays.h"
#include "../../include/lib/k_drivers.h"
#include "../../include/driverHeaders/peripheral_struct.h"
#include "../../include/interrupts/ic_bpt.h"
#include"../../include/interrupts/enable_irq.h"
#include"../../include/interrupts/devices_setup.h"
#include"../../include/mkMAU/mmu/root_pte.h"
#include"../../include/mkMAU/mmu/mmu_on.h"
#include"../../include/mkMAU/mmu/set_root_page_table_mmu.h"
#include"../lib/memcpy.h"
#include"../lib/setzero.h"
#include "../../include/mkMAU/mmu/bitmap.h"
#include "../../include/mkMAU/mmu/populate_bitmap.h"
#include"../../include/mkMAU/page_collect.h"
#include "../../include/mkMAU/mmu/identity_map_kernel.h"
#include "../../include/lib/meta_ext.h"
#include "../../include/mkMAU/mmu/load_extension.h"



#define META_EXT_ARRAY_SIZE 15 
#define K_DRIVER_ARRAY_SIZE 5 

/*
To store  all the hardware information ! 
*/
struct hardware_info g_hw = {0} ;


/*
This array stores the three pairs which makes one single dataset information for one single meta ext array ! 
first slot stores the base address of that meta ext array , next one store size of that meta ext array and next one stores the uniq id of the ssd controller , so now its a pair of 3 actuyally ! 
*/
uint64_t meta_ext_address_size_pair_array[META_EXT_ARRAY_SIZE] ; 

uint8_t meta_ext_address_size_pair_array_count =0 ;

/*
This variable gives us the very last assigned pid to any process ! 
*/
uint32_t last_assigned_pid = 0 ; 


struct k_driver_entry  k_driver_array[K_DRIVER_ARRAY_SIZE] ; 

uint8_t k_driver_array_count = 0 ; 





   /* We are populating all the above variuables on runtime while parsing dtb , because these will be used to know how much memory to give to the buffer for DMa and Queue size on runtime */

void bkernel_main(uintptr_t x0_register , uint64_t x1_register )
{ 

  uart_puts("\n\nKernel Running \n\n");

      
  /*
  Exporting the location of kernel start and kernel end , using the linker script markers ! 
  */
    extern char _kernel_start[];
    extern char _kernel_end[]; 


    
    
      uintptr_t kernel_start = (uintptr_t)_kernel_start ;
    uintptr_t kernel_end = (uintptr_t)_kernel_end ;




    uart_puts("\n Kernel Info \n");
    uart_puts("\n Kernel start == ");
    uart_puthex(kernel_start);
    uart_puts("\n");
    uart_puts("\n kernel end ==  ");
    uart_puthex(kernel_end);
    uart_puts("\n");

 


   
  // uart_puts(" \n We are extracting DBT Information now \n");

  uart_puts("\n Checking the magic Value for DTB \n");
  if(__builtin_bswap32(*(uint32_t *)x0_register)==0xd00dfeed)
  {

     uart_puts(" \n It is a dtb , extracting information !  \n");
      extracting_dbt_info(x0_register  , &g_hw) ; 
    uart_puts("\nI am outsiude dtb \n");
    uart_puthex(g_hw.mem_sec);
  }
  else
  {
    uart_puts("\n Its a BSP , extracting BSP info now !\n");
  }


  /* Initial Devices Setup  */

  



  /*
    Step -- > 

    Populate ic_code entry of peripheral devices , doing a lookup and checking if(interrupt-controller-phandle of peripheral == phanlde of interrupt controller) !
    In devices_setup.c ! 
    
  */

      extern uint16_t ssd_index_array[10];
extern uint8_t  ssd_index_array_count;

extern uint16_t ic_index_array[20];
extern uint8_t  ic_index_array_count;

devices_setup(&g_hw , ssd_index_array , ssd_index_array_count , ic_index_array , ic_index_array_count);



/* Step -->       DONE ! */


/* DECISION -- > First , We will turn on the irq line of SSD Controller only because it needs to fetch extensions binary from SSD to RAM ! */


/* Step -- >  
Now calling ic_code from peripheral_devices(SSD Controller) to turn their irq line on  or enabling Interrupt Lines  ! 
*/

 struct ic_bpt ic_bpt_node;
set_zero(&ic_bpt_node, sizeof(struct ic_bpt));
  uart_puts("\n H1 \n");

  struct device_entry* ic_ptr = NULL ;
   uart_puts("\n H2 \n");

 for(int i =0 ; i<ssd_index_array_count ; i++)
 {
  

  ic_ptr =( struct device_entry*)g_hw.devices[ssd_index_array[i]].interrupt_controller_phandle ; 


     memcopy(ic_bpt_node.mmio_base_mmio_size_pair_array , ic_ptr->mmio_base_size_array , sizeof(ic_ptr->mmio_base_size_array) );
     memcopy(ic_bpt_node.irq_cells, g_hw.devices[ssd_index_array[i]].irq_cells , sizeof(g_hw.devices[ssd_index_array[i]].irq_cells) );


     ic_bpt_node.total_number_of_elemnets = ic_ptr->mmio_base_size_array_count ; 
     ic_bpt_node.number_of_irq_cells = g_hw.devices[ssd_index_array[i]].irq_cells_count ; 

     ic_bpt_node.operation_code = 1 ; // We want to enable the irq line ! 
     ic_bpt_node.priority_value = g_hw.devices[ssd_index_array[i]].irq_priority ; 
     

     ic_ptr->ic_code(&ic_bpt_node);
   
     
      set_zero(&ic_bpt_node , sizeof(struct ic_bpt));
     
       ic_ptr=NULL;
   
 }



/* Step --> Done ! */


 

       /*
         Step -- > 
         Check if it is MMU , MPU or None ! 
       */

       if(g_hw.mem_sec==2)
       {
        uart_puts("Its MMU ! DO Paging ");

        /*
          Step -- > 1 
           We need to make a bitmap , whose every indexed bit will represent that indexed 4kb page in RAM ! 
           So we need to accolacte some space for the bitmap ! 
        */

        uintptr_t bitmap =0; 


     uint32_t size_of_bitmap =    make_bitmap(g_hw.ram_size , &g_hw , &bitmap) ; 



       // Filling the whole bitmap before populating it , 0xFF means every bit is 1 , that is every page is free ! 
     uint8_t* bitmap_bytes = (uint8_t*)bitmap ; 
     uint8_t  fill_value = 0xFF ; 

     for(uint32_t b = 0 ; b < size_of_bitmap ; b++)
     {
         bitmap_bytes[b] = fill_value ; 
     }


     /*
       Step --> 2 
       Now we have to populate the Bitmap but before that we need to collect all those pages which covers the reserved regions , the kernel range and the bitmap itself also ! 
     */

     uint32_t base_page =0 ; 

     // Marking the reserved regions first ! 

     for(int i =0 ; i<g_hw.rsv_count ; i++)
     {
   uint32_t total_continous_pages =      page_collect(g_hw.rsv_regions[i].start , g_hw.rsv_regions[i].end ,&base_page , g_hw.min_mem_allocation , g_hw.ram_base_address,g_hw.ram_base_address+g_hw.ram_size ) ; 

      for(uint32_t j =0 ; j<total_continous_pages ; j++)
      {
        uint64_t arr[1] ; 
        arr[0] = base_page+ j ; 
         populate_bitmap(bitmap , size_of_bitmap ,arr , 1 , 0 ) ; 
      }

     }

     // Marking the kernel 

     uint32_t total_continous_pages =  page_collect(kernel_start, kernel_end ,&base_page , g_hw.min_mem_allocation , g_hw.ram_base_address,g_hw.ram_base_address+g_hw.ram_size ) ; 

      for(uint32_t j =0 ; j<total_continous_pages ; j++)
      {
        uint64_t arr[1] ; 
        arr[0] = base_page+ j ; 
         populate_bitmap(bitmap , size_of_bitmap ,arr , 1 , 0 ) ; 
      }

      // Marking the bitmap now 

      total_continous_pages =  page_collect(bitmap, bitmap+size_of_bitmap ,&base_page , g_hw.min_mem_allocation , g_hw.ram_base_address,g_hw.ram_base_address+g_hw.ram_size ) ; 

      for(uint32_t j =0 ; j<total_continous_pages ; j++)
      {
        uint64_t arr[1] ; 
        arr[0] = base_page+ j ; 
         populate_bitmap(bitmap , size_of_bitmap ,arr , 1 , 0 ) ; 
      }



     /*
      Step --> 3 
      Now using the max_processes , we need to allocate some space for the root_pte_array
     */

   struct root_pte_entry* root_pte_array =   root_pte_array_setup(&g_hw,bitmap,size_of_bitmap) ; 
   uint32_t root_pte_array_count = 0 ; 

     /*
     Step --> 4 
     Our root_pte_array is set , now we need to allocate a page of min_mem_allocation(4096) bytes size and put address or index of that page inside the root_pte_array  with pid as 0 
     which signifies the kernel ! 
     */

     root_pte_set_kernel(&g_hw , bitmap , size_of_bitmap) ;  
     root_pte_array++ ; 

     /*
       Step --> 5
       Our root page table entry is ready for our kernel  , 
       Now we need to idenity map the whole RAM for our kernel ! 
     */

     identity_map_kernel(&g_hw , bitmap , size_of_bitmap , root_pte_array) ; 

        
     /*
        Step --> 6 
        give the root page table of the kernel to the MMU ! and turn MMU on ! 
     */

     for(int i =0 ; i<g_hw.max_processes ; i++)
     {
      if(root_pte_array[i].pid==0)
      {
          set_root_page_table_mmu(g_hw.ram_base_address+root_pte_array[i].page_index*g_hw.min_mem_allocation) ; 
          break;
      }
     }

     turn_mmu_on() ; 


     /*
      Step -->
      Setting up the k-drivers , allocating them one queue and one buffer and populating our k_driver_array ! 
     */

     set_k_drivers(ssd_index_array , ssd_index_array_count , &g_hw , bitmap , size_of_bitmap) ; 


     /*
     Step --> 
     We will fetch the meta-ext arrays now , out of SSD , so that later we can use them in any way we want !
     Ofcourse we will use that to fetch any particular extension we want !
     */

     
       fetch_meta_ext_arrays(&g_hw , ssd_index_array , ssd_index_array_count , bitmap , size_of_bitmap ) ; 

       uart_puts("\n arrays fetched \n") ; 


        /*
    Step --> 
      we have the meta ext arrays now , now we will do fetch those extensions whose load at boot is 1(means automatic load at boot) and device type is 0 (means ssd device extension )
    */   


       extern struct meta_ext_array_entry meta_ext_array_matrix[] ;
       extern uint8_t meta_ext_array_matrix_size ;

       // Every element of the matrix is the meta ext array of one SSD controller ! 
       for(int i = 0 ; i < meta_ext_array_matrix_size ; i++)
       {
           struct meta_ext* entries = (struct meta_ext*) meta_ext_array_matrix[i].base_address ;   // First meta ext entry of this array ! 
           uint32_t entries_count = meta_ext_array_matrix[i].size / sizeof(struct meta_ext) ;      // How many entries it has ( the sentinel is also counted ) ! 

           for(uint32_t k = 0 ; k < entries_count ; k++)
           {
               if(entries[k].uniq_id == 0xFFFFFFFFu)
               {
                   break ;   // Sentinel entry , no more extensions in this array ! 
               }

               // Automatic load at boot and extension type 0 ( ssd device extension ) ! 
               if(entries[k].load_at_boot_extension == 1 && entries[k].extension_type == 0)
               {
                   root_pte_array_count = load_extension(&entries[k] , root_pte_array , root_pte_array_count , bitmap , size_of_bitmap , &g_hw , ssd_index_array , ssd_index_array_count) ;
               }
           }
       }

       uart_puts("\n also done \n") ;



       


       

  
       
    
    
        
       }
       else if(g_hw.mem_sec==1)
       {
        uart_puts("Its MPU ! ") ; 
       }
       else
       {
        uart_puts("Its None ! ") ; 
       }


   
    
}