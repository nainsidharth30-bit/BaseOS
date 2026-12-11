#include"../../../include/lib/meta_ext.h"
#include"../../../include/lib/k_drivers.h"
#include"../../../include/driverHeaders/uart.h"
#include"../../../include/mkMAU/mmu/root_pte.h"
#include"../../../include/mkMAU/mmu/set_stage.h"
#include"../../../include/mkMAU/mmu/pte_populate.h"
#include"../../../include/lib/dbt.h"
#include"../../../include/lib/memcpy.h"
#include"../../../include/lib/setzero.h"
#include"../../../include/driverHeaders/peripheral_struct.h"
#include"../../../include/mkMAU/mkmau_utils.h"

#define K_DRIVER_ARRAY_SIZE 5

/*
Added : the virtual address where every extension starts inside its own address space !
It must be the same address the extension is linked at ! ( 0x42000000 is the address first_extension was linked at , change it if you decide another one )
*/
#define EXTENSION_VIRTUAL_BASE 0x42000000ULL


void set_sector_in_bpt(struct peripheral_request_bpt* bpt , uint64_t sector) ;


#include<stdint.h>
#include<stddef.h>

uint32_t load_extension(struct meta_ext* mte , struct root_pte_entry* root_pte_array , uint32_t root_pte_array_count , uintptr_t bitmap , uint32_t size_bitmap , struct hardware_info* out_info ,  uint16_t* ssd_index_array , uint8_t ssd_index_array_count  )
{

    /*
    Step --> 1
    Before loading any extension  , we must set the stage for it !
    */

        root_pte_array_count =  set_stage(bitmap , size_bitmap , out_info , root_pte_array , root_pte_array_count) ;

    /*
    Step --> 2
    Now , from the mte , we will extract the uniq_id , get the proper device and its connected k-driver , form the peripheral_request_bpt and fetch the extension properly !
    */

    uint32_t uniq_id = mte->uniq_id ;
    struct device_entry* device = NULL ;

    for(int i =0 ; i<ssd_index_array_count ; i++)
    {
        if(out_info->devices[ssd_index_array[i]].uniq_id == uniq_id)
        {
              device = &out_info->devices[ssd_index_array[i]] ;
              break;
        }
    }

    /*
    Step --> 3
    We got the correct ssd device , now its time to create the peripheral_request bpt
    */

    struct peripheral_request_bpt bpt ;

    set_zero(&bpt , sizeof(struct peripheral_request_bpt)) ;

    memcopy(bpt.mmio_base_size_pair_array , device->mmio_base_size_array , sizeof(bpt.mmio_base_size_pair_array)) ;
    bpt.number_of_elements_mbspa = device->mmio_base_size_array_count ;

     // Now we will iterate over the k-drivers array and will get the quuee and buffer data for our bpt

        extern struct k_driver_entry k_driver_array[K_DRIVER_ARRAY_SIZE] ;
   extern uint8_t k_driver_array_count ;

     for(int i =0 ; i<k_driver_array_count ; i++)
     {
        if(k_driver_array[i].uniq_id == device->uniq_id)
        {
            bpt.size_of_buffer = k_driver_array[i].buffer_size ;
            bpt.size_of_queue = k_driver_array[i].queue_size ;
            bpt.size_of_baa =1 ;
            bpt.size_of_qaa = 1 ;
            bpt.queues_address_array[0] = k_driver_array[i].queue_base_address ;
            bpt.buffer_addresses_array[0] = k_driver_array[i].buffer_base_address ;
            break;
        }
     }

     bpt.operation_data_array[0] = 2 ; // Means its a read operation !
     uint64_t sector = mte->sector_number ;

     // ( changed : now it rounds up and also counts the sectors skipped by byte_offset , so the last partial sector is not lost )
     uint32_t total_sectors_to_read = (mte->size_of_extension + mte->byte_offset + bpt.size_of_buffer - 1)/bpt.size_of_buffer ; // size of buffer is equal to size of one sector !

     /*
     Now , our extension can may span more than one sector  , so it is our duty or work to read buffers properly and put the thing there !
     */

     /*
     Step --> 4
     Now we have extension size , we must alloocate space or pages for that extension to load that extension inside those pages !
     We will do it this way , we use two variables , one tells number of pages allocated till now ( we are not allocating all the pages in one go) , another tells how many bytes we had loaded , so extension_size - bytes_loaded tells how many bytes are still needed to load , we will call the function or k-driver , extract some sector and from buffer copy that in proper page and will allocate more page on the go !
     We absolutely do not want to assign all the space required by extension in one go , because that absolutely means that there can be multiple pages , we do need to keep record of page number and the fact if they are filled or empty , so it will be on demand memory allocation and filling of that page !
     The thing is that we need to track how many bytes of some pages are being used to fill that page , and need to tackle situations like where page is filled but still some bytes of buffer remains !
     */


       // ( changed : now it rounds up , 5000 bytes need 2 pages , the old division gave 1 )
       uint32_t pages_needed = (mte->size_of_extension + out_info->min_mem_allocation - 1)/out_info->min_mem_allocation  ;

       if(!pages_needed)
       {
         // if pages needed is zero than it is 1
         pages_needed = 1 ;
       }

       /*
       ---------------------- Everything below is added ----------------------
       */

       uint32_t page_size = out_info->min_mem_allocation ;   // Size of one page , comes from the dtb !
       uint64_t bytes_loaded = 0 ;                           // How many extension bytes are already inside the pages , when it reaches the extension size we are done !
       uint32_t page_number = 0 ;                            // Which page of the extension we are filling now ( 0 , 1 , 2 ... ) , it decides the virtual address of the page !

       uint8_t* buffer = (uint8_t*) bpt.buffer_addresses_array[0] ;   // The buffer where the k-driver puts one sector !
       uint32_t buffer_pos = mte->byte_offset % bpt.size_of_buffer ;  // From which byte of the buffer we copy now , the extension may start in the middle of a sector !
       uint8_t buffer_has_data = 0 ;                                  // 0 = buffer is empty or fully used , so a sector must be read before copying !

       sector = sector + mte->byte_offset / bpt.size_of_buffer ;      // If byte_offset is bigger than one sector , the whole sectors of it are skipped !

       /*
       Which root page table belongs to this extension ?
       set_stage just added its entry as the last entry of the root_pte_array , so we take it from there !
       ( if your set_stage puts the new entry somewhere else , change only this line )
       */
       uint64_t root_page_table_index = root_pte_array[root_pte_array_count - 1].page_index ;

       /*
       Attributes of every page of the extension , only bits 12 to 47 ( the physical address ) change per page !
          bit 0      : valid
          bit 1      : type = 1 ( at level 3 this means "this is a page" )
          bits 2-4   : memory_type = 0 ( normal RAM )
          bit 6      : AP[1] = 1 ( EL0 , the extension itself , can access it )
          bit 7      : AP[2] = 0 ( read / write )
          bits 8-9   : shareability = 3 ( inner shareable )
          bit 10     : access_flag = 1 ( mandatory )
          bit 11     : not_global = 1 ( this page belongs to one extension only )
          bit 53     : PXN = 1 ( the kernel never executes extension pages )
          bit 54     : UXN = 0 ( the extension must execute its own code )
       Right now the extension is one flat binary , so every page is read / write / execute ,
       later when code and data are separate , code pages must become read only !
       */
       uint64_t page_attributes_register = 0 ;
       page_attributes_register |= (1ULL << 0) ;
       page_attributes_register |= (1ULL << 1) ;
       page_attributes_register |= (0ULL << 2) ;
       page_attributes_register |= (1ULL << 6) ;
       page_attributes_register |= (0ULL << 7) ;
       page_attributes_register |= (3ULL << 8) ;
       page_attributes_register |= (1ULL << 10) ;
       page_attributes_register |= (1ULL << 11) ;
       page_attributes_register |= (1ULL << 53) ;

       /*
       ---------------------- Added part ends here ----------------------
       */

       while(pages_needed)
       {
         // Until the pages needed is not zero  , we must repeat the process !

         uint32_t current_page = allocate_page(bitmap , size_bitmap , 1 , 0) ;

         /*
         Added : physical address of this page , the kernel can write there directly because all RAM is identity mapped !
         We also clean the page , so the unused end of the last page is zero and never old garbage !
         */
         uint64_t page_physical_address = out_info->ram_base_address + (uint64_t)current_page * page_size ;
         set_zero((void*)page_physical_address , page_size) ;

         /*
         Added : now we put this page inside the page table hierarchy of this extension ,
         page number 0 goes to EXTENSION_VIRTUAL_BASE , page number 1 to the next 4 KB and so on ,
         so even if the physical pages are scattered , the extension sees one continuous block !
         */
         uint64_t virtual_address = EXTENSION_VIRTUAL_BASE + (uint64_t)page_number * page_size ;
         uint64_t this_attrs = page_attributes_register | (page_physical_address & 0x0000FFFFFFFFF000ULL) ;

         pte_population(out_info->ram_base_address , root_page_table_index , virtual_address , this_attrs , page_size , bitmap , size_bitmap) ;

         // Until this page is completely filled  , we must not allocate another page , track this partcilaur page and feed it bytes !

         uint32_t page_pos = 0 ;   // How many bytes of THIS page are filled !

         while(page_pos < page_size && bytes_loaded < mte->size_of_extension)
         {
            // The buffer is empty , so ask the k-driver for the next sector !
            if(!buffer_has_data)
            {
               set_sector_in_bpt(&bpt , sector) ;
               device->peripheral_code(&bpt) ;
               /*
                Our k-driver is polling Based !    Means synchronous !
                Now we can check the buffer and copy the extension bytes !
               */
               buffer_has_data = 1 ;
            }

            // We copy the smallest of three : what is left in the buffer , what is left in this page , what is left of the extension !
            uint32_t bytes_to_copy = bpt.size_of_buffer - buffer_pos ;

            if(page_size - page_pos < bytes_to_copy)
            {
               bytes_to_copy = page_size - page_pos ;   // The page will be full before the buffer is finished , the rest of the buffer stays for the next page !
            }
            if(mte->size_of_extension - bytes_loaded < bytes_to_copy)
            {
               bytes_to_copy = mte->size_of_extension - bytes_loaded ;   // The extension finishes before the buffer ends , the rest of the buffer is not ours !
            }

            memcopy((uint8_t*)(page_physical_address + page_pos) , buffer + buffer_pos , bytes_to_copy) ;

            page_pos = page_pos + bytes_to_copy ;
            buffer_pos = buffer_pos + bytes_to_copy ;
            bytes_loaded = bytes_loaded + bytes_to_copy ;

            // The whole buffer is used , so next time a new sector must be read !
            if(buffer_pos == bpt.size_of_buffer)
            {
               buffer_pos = 0 ;
               sector++ ;
               buffer_has_data = 0 ;

               total_sectors_to_read-- ;
            }
         }

         page_number++ ;
         pages_needed-- ;
       }

       /*
       Added : all the bytes of the extension are now inside its pages and the pages are inside its page table !
       Later , when caches are turned on , the data cache must be cleaned and the instruction cache invalidated here before the extension runs !
       */

}


void set_sector_in_bpt(struct peripheral_request_bpt* bpt , uint64_t sector)
{
   for(int b = 0 ; b < 8 ; b++)
   {
      bpt->operation_data_array[1 + b] = (uint8_t)((sector >> (8 * b)) & 0xFF) ;
   }
}