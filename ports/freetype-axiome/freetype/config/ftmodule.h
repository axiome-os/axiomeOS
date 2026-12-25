/* Custom ftmodule.h for axiomeOS: only TrueType-related modules.
   We only need the TrueType driver, sfnt helper, smooth/aa rasterizer,
   monochrome rasterizer, and autofit hinter. All other font format
   modules (Type1, CFF, BDF, PCF, PFR, T42, WinFNT, etc.) are omitted
   to avoid undefined references and keep the library small. */

FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
FT_USE_MODULE( FT_Renderer_Class, ft_raster1_renderer_class )

/* EOF */
